/* P-9 B1b: FAST series stream to the PC — a cut-down core/stream.c (Ch-036 §7; "upload as a stream of blocks"). The S1 build
 * has no stream.c (app/SKIP: its CSI sources, Rice, R2, rate reduction, transforms write scope8/scope9 registers through fm_*);
 * here — only what the series needs, from stream.c with unchanged meaning: the DPS2 block header and CRC-32 (slice-by-8), USB blocks of
 * 512 padded with zeros, "no copy" (a 512-byte head as a copy + the rest of the frame straight from memory by DMA, zc_bounce), USB job
 * tickets (gap_*), STREAM_RESEND resends, ZLP after the end, "PC does not read for 8 s" (usb_orphan), USB gone (stream_usb_gone).
 * P-10 Z1 (F6): also Wi-Fi (transport 1) — kind 5 = frame header + the first ≤ 1 412 samples, the rest of the frame — kind-0 blocks of ≤ 1 428
 * samples, the "first sample number" continues the count; a block does not cross into the next frame (Ch-036 §7.2, Ch-037 §5). Blocks go in
 * kind-6 ESP module frames of ≤ 5 blocks by the module's credit (like the former stream.c stream_step); every block (and any frame piece) is resent
 * again from the series memory by block number.
 *
 * SERIES_READ stream blocks (Ch-036 §7): 0 — description (kind 1, JSON with the "series" object — series_desc_json); then for each frame in
 * series order: a gap (kind 3, reason 6: u32 6, u32 lost, u32 number before, u32 number after), if by the FPGA design numbers frames were
 * lost before the frame (except frame 0 of the series); marks (kind 4: u32 type, u32 0, u32 frame number in order, u32 0) — 0x103 CSI FIFO
 * overflow, 0x104 header corrupted, 0x105 number out of order, 0x106 frame unloaded again; the frame (kind 5: 16 bytes of the FPGA design header as
 * is + samples, "first sample number" = timestamp × 16 (two channels × 8), sample count = L × 16); at the end — the end (kind 2, JSON).
 * Every block is remembered in the plan (kind, frame number, which mark), so any block is resent again from the series memory while the series
 * holds the memory and it is the same series; otherwise — a gap of reason 1 (like stream.c). Frames in memory do not change: the CPU does not
 * write the slots, the cache lines of the frame are invalidated before the CRC (ring_go cleaned the whole cache at series start). */
#include "hw.h"
#include "proto.h"
#include "stream.h"
#include "usb_musb.h"
#include "events.h"
#include "series.h"
#include "series_acct.h"
#include "spi_esp.h"

#define DPS2_MAGIC      0x32535044u     /* "DPS2" */
#define DPS2_HDR        32u
#define DPS2_PAYLOAD    1428u           /* the description and the end are no longer than a Wi-Fi block (like stream.c) */
#define TRANSPORT_ESP_UDP 1u
#define TRANSPORT_USB     2u
#define GAPS            32u             /* 512-byte buffers: small blocks and frame heads (stream.c USB_GAPS) */
#define RQ_MAX          32u
#define WIFI_PAY        1428u           /* Wi-Fi block data (DPS2_PAYLOAD): kind 5 — 16 header + 1 412 samples */
#define WIFI_PIECES     35u             /* pieces of an 8-bit frame over Wi-Fi: 48 656 bytes = 1 428 + 33 × 1 428 + 1 104 (Ch-037 §5) */
#define SS_PLAN         (2u + CSI_SER_MAX * (5u + WIFI_PIECES))   /* stream blocks: 2 + frames × (gap + 4 marks + frame pieces) */
#define ESP_BLOCKS      5u              /* blocks per kind-6 ESP module frame: 5 × 1 460 ≤ SPI_ESP_MAXDATA (like stream.c FRAME_BLOCKS) */
#define ESP_TYPE        6u
#define ESP_GAP_US      20u
#define STREAM_ORPHAN_MS 8000u          /* stream.c: the PC does not read EP1 for 8 s — the stream ends itself */
#define CRC_PIECE       8192u

enum { K_DATA = 0, K_DESC = 1, K_END = 2, K_GAP = 3, K_MARK = 4, K_FRAME = 5 };
enum { ST_CLOSED = 0, ST_DATA = 1, ST_END = 2, ST_DONE = 3 };
enum { PH_GAP = 0, PH_MARK0 = 1, PH_FRAME = 5, PH_CONT = 6 };   /* steps of one frame: gap, marks 0…3, frame, continuation (Wi-Fi) */
/* plan: block seq = kind | mark or frame piece << 3 (6 bits) | frame number in order << 9 */
#define PL(kind, sel, fi) ((u32)(kind) | (u32)(sel) << 3 | (u32)(fi) << 9)
#define PL_SEL(p) (((p) >> 3) & 63u)
#define PL_FI(p)  ((p) >> 9)

static const struct { u32 bit, type; } mk[4] = {
	{ SA_M_FIFO, 0x103 }, { SA_M_BADHDR, 0x104 }, { SA_M_ORDER, 0x105 }, { SA_M_DUP, 0x106 } };

static struct {
	u32 state, id, sid, first, count, fi, phase, piece, transport;
	u32 next_seq, frames, resent, unavailable, errors, zlp_sent, rq_n;
	struct { u32 first, count; } rq[RQ_MAX];
	u32 max_plen, gap_i, t0_us, t1_us;
	u64 bytes;
	u32 frame_seq, flow_checked, nb, nseg, seg_bytes, desc_pending;   /* Wi-Fi: the ESP module frame being assembled */
	struct spi_esp_flow fl;
	struct spi_esp_seg seg[2 * ESP_BLOCKS];
} st;
static u32 whdr[ESP_BLOCKS][(DPS2_HDR + 16u) / 4];     /* Wi-Fi: block headers (and small block data) of the module frame */
static u32 plan[SS_PLAN];                       /* block seq: PL(kind, mark / piece, frame number in order) */
static u8 descbuf[2048] __attribute__((aligned(64)));
static u8 endbuf[2048] __attribute__((aligned(64)));
static u32 gapbuf[GAPS][512 / 4] __attribute__((aligned(64)));
static u32 gap_tk[GAPS], gap_cur;
static u8 gap_used[GAPS];

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

/* ---- CRC-32 (zlib), slice-by-8 — like stream.c crc_init / crc_cont / crc_svc ---- */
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

static u32 crc_cont(u32 crc, const void *p, u32 n)
{
	const u8 *b = p;
	u32 c = ~crc;

	crc_init();
	while (n && ((uintptr_t)b & 3)) {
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

static u32 crc_svc(u32 crc, const u8 *p, u32 n)   /* 8 KB at a time, the DMA queue is served between pieces (stream.c) */
{
	while (n > CRC_PIECE) {
		crc = crc_cont(crc, p, CRC_PIECE);
		p += CRC_PIECE;
		n -= CRC_PIECE;
		usb_data_service();
	}
	return crc_cont(crc, p, n);
}

/* Block header: data — d[0..plen) (not necessarily right after the header). */
static void hdr(u8 *b, u32 kind, u32 seq, u64 first, u32 nsamp, const u8 *d, u32 plen)
{
	put32(b, DPS2_MAGIC);
	b[4] = (u8)st.id; b[5] = (u8)kind; b[6] = 0; b[7] = 8;
	put32(b + 8, seq);
	put32(b + 12, (u32)first); put32(b + 16, (u32)(first >> 32));
	put32(b + 20, nsamp);
	put32(b + 24, plen);
	put32(b + 28, crc_svc(crc_cont(0, b, 28), d, plen));
}

static u32 usb_len(u32 plen) { return (DPS2_HDR + plen + 511u) & ~511u; }

/* ---- 512-byte buffers with USB job tickets (stream.c gap_free / gap_take / gap_sent) ---- */
static int gap_free(void)
{
	u32 i = st.gap_i % GAPS;
	return !gap_used[i] || (s32)(usb_data_done() - gap_tk[i]) >= 0;
}

static u8 *gap_take(void)
{
	gap_cur = st.gap_i++ % GAPS;
	return (u8 *)gapbuf[gap_cur];
}

static void gap_sent(void)
{
	gap_tk[gap_cur] = usb_data_queued();
	gap_used[gap_cur] = 1;
}

/* ---- blocks ---- */
static void small_send(u8 *g, u32 kind, u32 seq, u64 first, const u32 w[4])
{
	memset(g, 0, 512);
	for (u32 i = 0; i < 4; i++)
		put32(g + DPS2_HDR + 4 * i, w[i]);
	hdr(g, kind, seq, first, 0, g + DPS2_HDR, 16);
	usb_data_send(g, 512);
	gap_sent();
	st.bytes += 512;
}

static void unavailable(u32 seq)                  /* the block is gone (series memory released / another series): gap of reason 1 */
{
	u32 w[4] = { 1, 0, st.next_seq, 0 };
	small_send(gap_take(), K_GAP, seq, 0, w);
	st.unavailable++;
}

/* Frame (kind 5): a 512 head = header + the first ≤ 480 bytes as a copy, the rest — in one job straight from the slot (up to 480 bytes past the end
 * of the frame in the job are padding, the PC skips it; the slot memory and beyond is DRAM, read only). */
static int frame_send(u32 seq, const struct ser_frame *f)
{
	const u8 *d = (const u8 *)(uintptr_t)f->addr;
	u32 n0 = f->len < 512 - DPS2_HDR ? f->len : 512 - DPS2_HDR, m = f->len - n0;
	u8 *g = gap_take();

	dcache_invalidate((void *)(uintptr_t)f->addr, (f->len + 63u) & ~63u);   /* CSI wrote bypassing the cache; the slot is 64-aligned */
	memcpy(g + DPS2_HDR, d, n0);
	if (n0 < 512 - DPS2_HDR)
		memset(g + DPS2_HDR + n0, 0, 512 - DPS2_HDR - n0);
	put32(g, DPS2_MAGIC);
	g[4] = (u8)st.id; g[5] = K_FRAME; g[6] = 0; g[7] = 8;
	put32(g + 8, seq);
	put32(g + 12, (u32)f->first); put32(g + 16, (u32)(f->first >> 32));
	put32(g + 20, f->nsamp);
	put32(g + 24, f->len);
	put32(g + 28, crc_svc(crc_cont(0, g, 28), d, f->len));
	usb_data_send(g, 512);
	gap_sent();
	st.bytes += 512;
	if (m) {
		u32 len = (m + 511u) & ~511u;
		usb_data_send_nc(d + n0, len);
		st.bytes += len;
	}
	return 1;
}

/* ---- Wi-Fi (P-10 Z1, Ch-037 §5): block seq → ESP module frame segments (header in whdr, data — from the series memory) ---- */
static void wseg(const void *p, u32 bytes)
{
	st.seg[st.nseg].p = (const u32 *)p;
	st.seg[st.nseg].words = (bytes + 3u) / 4u;
	st.seg_bytes += st.seg[st.nseg].words * 4u;
	st.nseg++;
}

static void wsmall(u32 kind, u32 seq, u64 first, const u32 w[4])
{
	u8 *g = (u8 *)whdr[st.nb++];

	for (u32 i = 0; i < 4; i++)
		put32(g + DPS2_HDR + 4 * i, w[i]);
	hdr(g, kind, seq, first, 0, g + DPS2_HDR, 16);
	wseg(g, DPS2_HDR + 16u);
}

/* Frame piece: 0 — kind 5 (frame header 16 + ≤ 1 412 samples), j ≥ 1 — kind 0 (≤ 1 428 samples from byte 1 428·j of the frame). */
static void wpiece(u32 seq, const struct ser_frame *f, u32 j)
{
	const u8 *d = (const u8 *)(uintptr_t)f->addr + j * WIFI_PAY;
	u32 off = j * WIFI_PAY, plen = f->len - off < WIFI_PAY ? f->len - off : WIFI_PAY, a0, a1;
	u8 *g = (u8 *)whdr[st.nb++];
	u64 first = f->first;

	a0 = (u32)(uintptr_t)d & ~63u;                  /* CSI wrote bypassing the cache: the piece's lines (the slot is 64-aligned, the CPU does not write it) */
	a1 = ((u32)(uintptr_t)d + plen + 63u) & ~63u;
	dcache_invalidate((void *)(uintptr_t)a0, a1 - a0);
	if (j)                                          /* sample offset in the frame (without the 16-byte header); two channels — / 2 ❓ (Ch-036 §7.2) */
		first += (u64)(off - 16u) * f->k / 16u;
	hdr(g, j ? K_DATA : K_FRAME, seq, first, j ? plen : plen - 16u, d, plen);
	wseg(g, DPS2_HDR);
	wseg(d, plen);                                  /* plen is a multiple of 4: frame — 16 + L × 16 bytes, piece — 1 428 */
}

/* no jump table: pincheck (the pin gate) does not analyse it — 108 instructions would remain unchecked */
__attribute__((optimize("no-jump-tables"))) static void wblock(u32 seq)
{
	u32 p = plan[seq], kind = p & 7u, sel = PL_SEL(p), fi = PL_FI(p);
	struct ser_frame f;

	if (kind == K_DESC || kind == K_END) {
		const u8 *b = kind == K_DESC ? descbuf : endbuf;
		wseg(b, DPS2_HDR + get32(b + 24));
		st.nb++;
		return;
	}
	if (!series_frame(st.sid, fi, &f)) {
		u32 w[4] = { 1, 0, st.next_seq, 0 };
		wsmall(K_GAP, seq, 0, w);
		st.unavailable++;
		return;
	}
	if (kind == K_GAP) {
		u32 w[4] = { 6, f.lost, f.prev_no, f.no };
		wsmall(K_GAP, seq, f.first, w);
	} else if (kind == K_MARK) {
		u32 w[4] = { mk[sel].type, 0, fi, 0 };
		wsmall(K_MARK, seq, f.first, w);
	} else if ((kind == K_FRAME || kind == K_DATA) && sel * WIFI_PAY < f.len)
		wpiece(seq, &f, kind == K_FRAME ? 0u : sel);
	else {
		u32 w[4] = { 1, 0, st.next_seq, 0 };   /* no such piece (never happens) */
		wsmall(K_GAP, seq, 0, w);
		st.unavailable++;
	}
}

/* Block seq by the plan (new or resend). 1 — queued. */
static int block_send(u32 seq)
{
	u32 p = plan[seq], kind = p & 7u, sel = PL_SEL(p), fi = PL_FI(p);
	struct ser_frame f;

	if (kind == K_DESC || kind == K_END) {
		u8 *b = kind == K_DESC ? descbuf : endbuf;
		usb_data_send(b, usb_len(get32(b + 24)));
		st.bytes += usb_len(get32(b + 24));
		return 1;
	}
	if (!series_frame(st.sid, fi, &f)) {
		unavailable(seq);
		return 1;
	}
	if (kind == K_GAP) {
		u32 w[4] = { 6, f.lost, f.prev_no, f.no };
		small_send(gap_take(), K_GAP, seq, f.first, w);
		return 1;
	}
	if (kind == K_MARK) {
		u32 w[4] = { mk[sel].type, 0, fi, 0 };
		small_send(gap_take(), K_MARK, seq, f.first, w);
		return 1;
	}
	return frame_send(seq, &f);
}

static void json_seal(u8 *b, u32 kind, int n)
{
	if (n < 0)
		n = 0;
	if ((u32)n > DPS2_PAYLOAD)
		n = DPS2_PAYLOAD;
	memset(b + DPS2_HDR + n, 0, usb_len((u32)n) - DPS2_HDR - (u32)n);   /* padding to 512 (≤ 1 536 < 2 048) */
	hdr(b, kind, st.next_seq, 0, 0, b + DPS2_HDR, (u32)n);
	plan[st.next_seq++] = kind;
}

static void desc_make(void)
{
	char *t = (char *)descbuf + DPS2_HDR;
	int n, m;

	n = ksnprintf(t, DPS2_PAYLOAD, "{\"v\":1,\"stream\":%u,\"source\":\"series\",\"bits\":8,\"codec\":\"raw\",\"sample_rate\":%u,"
		      "\"sample\":\"byte\",\"block_payload\":%u,\"core\":\"%s\",\"transport\":\"%s\",", st.id,
		      series_rate_sps(), st.max_plen, CORE_VERSION, st.transport == TRANSPORT_ESP_UDP ? "wifi" : "usb");
	m = series_desc_json(t + n, DPS2_PAYLOAD - 1u - (u32)n, st.first, st.count);
	if (m > 0)
		n += m;
	else
		n--;                                    /* without the series object — remove the comma */
	t[n++] = '}';
	json_seal(descbuf, K_DESC, n);
}

static void end_make(void)
{
	char *t = (char *)endbuf + DPS2_HDR;
	int n, m;

	n = ksnprintf(t, DPS2_PAYLOAD, "{\"v\":1,\"stream\":%u,\"end\":true,\"blocks\":%u,\"frames\":%u,\"resent\":%u,"
		      "\"unavailable\":%u,", st.id, st.next_seq + 1u, st.frames, st.resent, st.unavailable);
	m = series_end_json(t + n, DPS2_PAYLOAD - 1u - (u32)n, st.frames);
	if (m > 0)
		n += m;
	else
		n--;
	t[n++] = '}';
	json_seal(endbuf, K_END, n);
}

/* The next block in order → plan; 0 — no more frames. */
static int next_block(void)
{
	struct ser_frame f;

	while (st.fi < st.first + st.count) {
		if (st.next_seq >= SS_PLAN - 1u)
			return 0;                           /* plan full (never happens: 6 blocks per frame with margin) — end */
		if (!series_frame(st.sid, st.fi, &f)) {
			st.errors++;
			st.fi = st.first + st.count;        /* memory released under the stream (never happens: SERIES_STOP 1 — E_BUSY) */
			return 0;
		}
		if (st.phase == PH_GAP) {
			st.phase = PH_MARK0;
			if (f.lost && st.fi) {
				plan[st.next_seq] = PL(K_GAP, 0, st.fi);
				return 1;
			}
		}
		while (st.phase >= PH_MARK0 && st.phase < PH_FRAME) {
			u32 sel = st.phase - PH_MARK0;
			st.phase++;
			if (f.marks & mk[sel].bit) {
				plan[st.next_seq] = PL(K_MARK, sel, st.fi);
				return 1;
			}
		}
		if (st.phase == PH_CONT) {              /* Wi-Fi: the next frame piece — kind 0 */
			plan[st.next_seq] = PL(K_DATA, st.piece, st.fi);
			if (++st.piece * WIFI_PAY >= f.len) {
				st.fi++;
				st.phase = PH_GAP;
				st.frames++;
			}
			return 1;
		}
		plan[st.next_seq] = PL(K_FRAME, 0, st.fi);
		if (st.transport == TRANSPORT_ESP_UDP && f.len > WIFI_PAY) {
			st.phase = PH_CONT;                 /* frame longer than a Wi-Fi block: continuation as kind 0 */
			st.piece = 1;
			return 1;
		}
		st.fi++;
		st.phase = PH_GAP;
		st.frames++;
		return 1;
	}
	return 0;
}

/* ---- USB step (stream.c usb_step, series only) ---- */
static void usb_step(u32 budget_us)
{
	u32 t0 = time_us();

	while (time_us() - t0 < budget_us) {
		usb_data_service();
		if (usb_data_space() <= 2 || !gap_free())
			break;                              /* a frame — two jobs; the head and small blocks — a 512 buffer */
		if (st.rq_n) {
			u32 s = st.rq[0].first, k;
			if (!--st.rq[0].count) {
				for (k = 1; k < st.rq_n; k++)
					st.rq[k - 1] = st.rq[k];
				st.rq_n--;
			} else
				st.rq[0].first++;
			if (s < st.next_seq && block_send(s))
				st.resent++;
			continue;
		}
		if (st.state == ST_DATA) {
			if (next_block()) {
				block_send(st.next_seq);
				st.next_seq++;
				continue;
			}
			st.state = ST_END;
			continue;
		}
		if (st.state == ST_END) {
			end_make();
			block_send(st.next_seq - 1u);
			st.state = ST_DONE;
			st.t1_us = time_us();
			continue;
		}
		if (!st.zlp_sent && usb_data_send(0, 0))
			st.zlp_sent = 1;
		break;
	}
}

/* ---- Wi-Fi step (like stream.c stream_step for ESP: resends first, then new blocks; the module frame — by credit) ---- */
static void wifi_batch(void)
{
	if (st.desc_pending) {
		st.desc_pending = 0;
		wblock(0);
	}
	while (st.nb < ESP_BLOCKS && st.rq_n) {
		u32 s = st.rq[0].first, k;
		if (!--st.rq[0].count) {
			for (k = 1; k < st.rq_n; k++)
				st.rq[k - 1] = st.rq[k];
			st.rq_n--;
		} else
			st.rq[0].first++;
		if (s < st.next_seq) {
			wblock(s);
			st.resent++;
		}
	}
	while (st.nb < ESP_BLOCKS && (st.state == ST_DATA || st.state == ST_END)) {
		if (st.state == ST_DATA) {
			if (next_block()) {
				wblock(st.next_seq);
				st.next_seq++;
			} else
				st.state = ST_END;
			continue;
		}
		end_make();
		wblock(st.next_seq - 1u);
		st.state = ST_DONE;
		st.t1_us = time_us();
	}
}

static void wifi_step(u32 budget_us)
{
	u32 t0 = time_us(), used;

	if (!st.flow_checked) {
		st.flow_checked = 1;
		spi_esp_flow_init(&st.fl, ESP_GAP_US);
	}
	while ((used = time_us() - t0) < budget_us) {
		if (!st.nb)
			wifi_batch();
		if (!st.nb) {
			st.zlp_sent = 1;                    /* everything sent: the stream waits until the PC asks for a resend */
			break;
		}
		if (st.fl.on && !spi_esp_flow_wait(&st.fl, st.frame_seq, ESP_GAP_US, budget_us - used))
			break;
		if (spi_esp_frame_segs(ESP_TYPE, st.frame_seq, st.seg, st.nseg)) {
			st.errors++;                        /* blocks are in the plan: the PC will ask for them again */
			spi_esp_cs_pulse(ESP_GAP_US);
			if (st.errors > 64) {
				stream_stop();
				st.nb = st.nseg = st.seg_bytes = 0;
				break;
			}
		} else {
			spi_esp_cs_pulse(ESP_GAP_US);
			st.bytes += st.seg_bytes;
		}
		st.frame_seq++;
		st.nb = st.nseg = st.seg_bytes = 0;
	}
}

static int usb_orphan(void)                     /* stream.c usb_orphan: the PC does not read EP1 for 8 s — end without the end block and ZLP */
{
	static const char t[] = "\x01\x21\0\0series stream closed by the core: EP1 not read for 8 s";
	u8 e[sizeof t];

	if (usb_data_stall_ms() < STREAM_ORPHAN_MS)
		return 0;
	usb_data_service();
	if (usb_data_stall_ms() < STREAM_ORPHAN_MS)
		return 0;
	stream_stop();
	usb_data_unstick();
	st.zlp_sent = 1;
	memcpy(e, t, sizeof t - 1);
	e[2] = (u8)st.id;
	ev_post(EV_ERROR, e, sizeof t - 1);
	return 1;
}

/* ---- stream.h ---- */
static int running(void)
{
	return st.state == ST_DATA || st.state == ST_END || st.rq_n || st.nb || (st.state == ST_DONE && !st.zlp_sent);
}

/* USB gone (cable, USB_MODE 0, bus reset) — the stream ends itself: otherwise it would hold the series memory (SERIES_STOP 1 and ARM — E_BUSY)
 * until the next connection. */
static void gone_check(void)
{
	if (st.transport == TRANSPORT_USB && st.state != ST_CLOSED && !usb_ready() && (running() || !usb_data_idle()))
		stream_usb_gone();
}

int stream_running(void)
{
	gone_check();
	return running();
}
int stream_esp_flow_on(void) { return st.transport == TRANSPORT_ESP_UDP && running() && st.fl.on; }   /* esp_link.c temp_poll */
int stream_on_usb(void) { return st.transport != TRANSPORT_ESP_UDP; }

void stream_stop(void)
{
	if (st.state == ST_DATA || st.state == ST_END) {
		st.state = ST_DONE;
		st.t1_us = time_us();
	}
	st.rq_n = 0;
}

void stream_usb_gone(void)                      /* USB gone: jobs removed (DMA no longer reads the series memory) */
{
	if (st.state == ST_CLOSED)
		return;
	stream_stop();
	st.zlp_sent = 1;
	usb_data_drop();
}

void stream_step(u32 budget_us)
{
	if (!stream_running())
		return;
	if (st.transport == TRANSPORT_ESP_UDP) {   /* P-10 Z1: from esp_poll (esp_link.c), like the former Wi-Fi stream */
		wifi_step(budget_us);
		return;
	}
	if (usb_orphan())
		return;
	usb_step(budget_us);
}

int stream_unstick_tail(void)
{
	return !stream_running() && usb_data_unstick();
}

/* 1 = the series stream (or its USB jobs) still reads the series memory */
int series_stream_busy(void) { return st.state != ST_CLOSED && (stream_running() || !usb_data_idle()); }   /* stream_running: gone_check */

int stream_mem_busy(u32 addr, u32 len)
{
	(void)addr; (void)len;
	return series_stream_busy();                /* reads only the series memory; the series holds it (owner.c) */
}

static u32 stat(u8 *o)
{
	u32 v[39], el = (st.state == ST_DATA || st.state == ST_END) ? time_us() - st.t0_us : st.t1_us - st.t0_us;

	memset(v, 0, sizeof v);
	v[0] = st.state; v[1] = st.id; v[2] = st.next_seq; v[3] = 0; v[4] = SS_PLAN;
	v[5] = st.frames; v[6] = st.errors; v[7] = st.resent; v[8] = st.unavailable;
	v[9] = (u32)st.bytes; v[10] = (u32)(st.bytes >> 32);
	v[13] = el; v[18] = st.rq_n;
	v[30] = usb_data_drops();
	v[33] = usb_data_idle_us();                 /* P-9 Ts14 (P3): µs the USB DMA waited with a job queued (as stream.c [33]) */
	v[37] = usb_data_late_us();                 /* … estimated µs a job's end went unnoticed while another waited (stream.c [37]) */
	for (u32 i = 0; i < 39; i++)
		put32(o + 4 * i, v[i]);
	return 156;
}

int stream_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	u8 *o = r->out;
	u32 i, queued = 0;

	switch (cmd) {
	case C_STREAM2_OPEN:
		r->text = "this app streams a FAST series only: SERIES_READ 0x0242";
		return E_UNSUPPORTED;
	case C_STREAM2_CLOSE:
		if (st.state == ST_DATA)
			st.state = ST_END;                  /* the end block — after those already sent */
		r->out_len = stat(o);
		return OK;
	case C_STREAM2_RESEND:
		if (n < 4 || n < 4 + 8u * p[1])
			return E_BAD_LEN;
		if (st.state == ST_CLOSED || (p[0] != st.id))
			return E_STATE;
		for (i = 0; i < p[1]; i++) {
			u32 first = get32(p + 4 + 8 * i), count = get32(p + 8 + 8 * i);
			if (!count || first >= st.next_seq)
				continue;                       /* the block does not exist yet (and first + count across 2³² — review P-10 Z1, Z-3) */
			if (count > st.next_seq - first)
				count = st.next_seq - first;    /* only blocks already made, no wrap */
			if (count > 65536)
				count = 65536;
			if (st.rq_n >= RQ_MAX) {
				r->text = "resend queue full";
				return E_BUSY;
			}
			st.zlp_sent = 0;                    /* after the resends — ZLP again */
			st.rq[st.rq_n].first = first;
			st.rq[st.rq_n].count = count;
			st.rq_n++;
			queued += count;
		}
		put32(o, queued);
		put32(o + 4, 0);
		r->out_len = 8;
		return OK;
	case C_STREAM2_STAT:
		r->out_len = stat(o);
		return OK;
	}
	return E_UNKNOWN_CMD;
}

/* SERIES_READ (series.c checked the series, the frames and the transport): a stream of frames first … first + count − 1 of series sid. The reply — like
 * STREAM_OPEN (stream.c: u8 stream, u8 encoding, u8 bit width, u8 0, u32 largest block data, u32 blocks in the plan,
 * u32 largest USB block, u32 0). The description block goes out at once. */
int series_stream_open(u8 id, u8 transport, u32 sid, u32 first, u32 count, u32 frame_len, struct cmd_result *r)
{
	u8 *o = r->out;
	int wifi = transport == TRANSPORT_ESP_UDP;

	if (stream_running()) {
		r->text = "a series stream is running: STREAM_CLOSE first";
		return E_BUSY;
	}
	if (!wifi && !usb_ready()) {
		r->text = "USB is not connected (USB_MODE 0x0513 on, cable to the PC)";
		return E_STATE;
	}
	usb_data_unstick();                         /* the tail of a previous stream nobody has read for 2 s */
	if (!usb_data_idle()) {
		r->text = "USB data of the last stream still going: try again";
		return E_BUSY;
	}
	memset(&st, 0, sizeof st);
	memset(gap_used, 0, sizeof gap_used);
	usb_data_est_reset();                       /* P-9 Ts14: [33]/[37] of this stream only (the queue is idle here, checked above) */
	st.id = id;
	st.sid = sid;
	st.first = st.fi = first;
	st.count = count;
	st.transport = wifi ? TRANSPORT_ESP_UDP : TRANSPORT_USB;
	st.max_plen = wifi ? WIFI_PAY : frame_len;
	st.t0_us = time_us();
	st.state = ST_DATA;
	desc_make();                                /* block 0 */
	if (wifi)
		st.desc_pending = 1;                    /* block 0 — as the first module frame (Wi-Fi step from esp_poll) */
	else
		block_send(0);
	o[0] = id; o[1] = 0; o[2] = 8; o[3] = 0;
	put32(o + 4, st.max_plen);
	put32(o + 8, SS_PLAN);
	put32(o + 12, wifi ? DPS2_HDR + WIFI_PAY : usb_len(frame_len));
	put32(o + 16, 0);
	r->out_len = 20;
	return OK;
}

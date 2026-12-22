/* Native USB data path for the bare app (channels, USB): one holder of the device (usbfs), control on EP2 for
 * the Python side (ctypes, dposlib transport usb2), data on EP1 IN received by a thread with many queued URBs, DPS2 blocks
 * (each padded to 512) checked (CRC-32 zlib) and appended unpadded to a .dps2 file; d2u_to_npy turns a .dps2 into .npy:
 * raw payload at its byte offset, Rice per block (codec 1) or the FPGA Rice byte stream (codec 3, resync after gaps).
 * Build: dpos2/build_dps2usb.sh → dpos2/_dps2usb.so. No libusb (not installed): usbfs ioctls, as host/bench/usb_rx.c. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

long rice_decode(const uint8_t *in, size_t len, int mid, uint8_t *out, size_t cap);   /* rice_dec.c */
long rice_decode_upto(const uint8_t *in, size_t len, int mid, uint8_t *out, size_t cap, long *err);
/* patch/fpga/scope9/blk/rk_dec.c: FPGA Rice v1 (0xA5) and v2 (0xA6, B 4..16), u16 out (docs/63 §3) */
long rk_decode_upto(const uint8_t *in, size_t len, int mid, uint16_t *out, size_t cap, long *err);
long rk_decode_at(const uint8_t *in, size_t len, int mid, uint16_t *out, size_t cap, long *err, size_t *used, size_t *packets);
long rk_decode_n(const uint8_t *in, size_t len, int mid, uint16_t *out, size_t cap, long *err, size_t *used, size_t *packets,
                 size_t max_packets);
static int rk_header(const uint8_t *p, int B);

/* The packet at p (a header of B) and the next one form a chain: the next header has the same format and its block number
 * (bits 15..0) = this one's + the blocks of this packet (64 samples each, the short last one counts 1). A run of false
 * headers in the data (a flat signal: every few bytes) gives garbage that may end right before the next false header —
 * two "packets" in a row, but their numbers do not follow (review of 416bcf4). → 1 chained, 0 not. */
#define RK_PKT_MAX (512 * 64 + 64)    /* samples; a packet of up to 512 blocks (the 0xC2DA scheme: 256) */
static int rk_chained(const uint8_t *p, size_t len, int B, int mid)
{
	uint16_t tmp[RK_PKT_MAX];             /* one packet: PKT_BLOCKS 16 (v2, 1024 samples) .. 256 (scope8/s9 v1, 16384) blocks of 64 */
	long e = 0, k;
	size_t u = 0, np = 0;
	unsigned s1, s2;

	k = rk_decode_n(p, len, mid, tmp, sizeof tmp / sizeof tmp[0], &e, &u, &np, 1);
	if (np != 1 || k <= 0 || u + 8 > len || !rk_header(p + u, B) || p[u] != p[0])
		return 0;
	s1 = (unsigned)p[2] << 8 | p[3];
	s2 = (unsigned)p[u + 2] << 8 | p[u + 3];
	return s2 == ((s1 + ((unsigned)k + 63) / 64) & 0xFFFFu);
}

/* A packet header of an FPGA Rice stream with this B: v1 0xA5, (B-1) in bits 23..21 (B <= 8); v2 0xA6, (B-1) in 23..20. */
static int rk_header(const uint8_t *p, int B)
{
	return (p[0] == 0xA5 && B <= 8 && (p[1] >> 5) == B - 1) || (p[0] == 0xA6 && (p[1] >> 4) == B - 1);
}

struct d2u_stats {                      /* layout mirrored in dpos2/usbnative.py */
	uint64_t bytes_in;                  /* bytes read from EP1 */
	uint64_t payload;                   /* payload bytes of good data blocks */
	uint64_t blocks, bad_crc, bad_magic_512, seq_gaps, seq_back;
	uint64_t kind[4];
	uint64_t urb_errors, write_errors;
	uint32_t next_seq, end_seen, running, last_errno;
	double t_first, t_last;
};

struct d2u {
	int fd, iface, nurbs;
	size_t urb_size;
	struct usbdevfs_urb *urbs;
	unsigned char **bufs;
	int mmap_ok;
	int crc_hdr_only;                   /* data blocks (kind 0) carry the CRC of the header only (STREAM_OPEN arg3 bit 12) */
	pthread_t th;
	volatile int stop;
	FILE *out;
	unsigned char *stage;
	size_t stage_n, stage_cap;
	int have_seq;
	struct d2u_stats st;
};

static double now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int read_hex(const char *dir, const char *name, unsigned *v, int base)
{
	char p[512], b[32];
	FILE *f;
	snprintf(p, sizeof p, "/sys/bus/usb/devices/%s/%s", dir, name);
	if (!(f = fopen(p, "r")))
		return -1;
	if (!fgets(b, sizeof b, f)) {
		fclose(f);
		return -1;
	}
	fclose(f);
	*v = (unsigned)strtoul(b, NULL, base);
	return 0;
}

static int find_dev(unsigned vid, unsigned pid, char *path, size_t n)
{
	DIR *d = opendir("/sys/bus/usb/devices");
	struct dirent *e;
	if (!d)
		return -1;
	while ((e = readdir(d))) {
		unsigned v, p, bus, dev;
		if (read_hex(e->d_name, "idVendor", &v, 16) || read_hex(e->d_name, "idProduct", &p, 16) || v != vid || p != pid)
			continue;
		if (read_hex(e->d_name, "busnum", &bus, 10) || read_hex(e->d_name, "devnum", &dev, 10))
			continue;
		snprintf(path, n, "/dev/bus/usb/%03u/%03u", bus, dev);
		closedir(d);
		return 0;
	}
	closedir(d);
	return -1;
}

void *d2u_open(unsigned vid, unsigned pid, int iface)
{
	char path[64];
	struct d2u *h;
	struct usbdevfs_disconnect_claim dc = { .interface = (unsigned)iface, .flags = USBDEVFS_DISCONNECT_CLAIM_EXCEPT_DRIVER };

	if (find_dev(vid, pid, path, sizeof path)) {
		errno = ENODEV;
		return NULL;
	}
	h = calloc(1, sizeof *h);
	if (!h)
		return NULL;
	h->fd = open(path, O_RDWR | O_CLOEXEC);
	if (h->fd < 0) {
		free(h);
		return NULL;
	}
	strcpy(dc.driver, "usbfs");
	if (ioctl(h->fd, USBDEVFS_DISCONNECT_CLAIM, &dc) < 0) {
		unsigned ifn = (unsigned)iface;
		if (ioctl(h->fd, USBDEVFS_CLAIMINTERFACE, &ifn) < 0) {
			int e = errno;
			close(h->fd);
			free(h);
			errno = e;
			return NULL;
		}
	}
	h->iface = iface;
	return h;
}

/* Bulk transfer on any endpoint (control channel: OUT 0x02 / IN 0x82). Returns bytes or -errno. */
int d2u_bulk(void *hv, unsigned ep, unsigned char *buf, unsigned len, unsigned timeout_ms)
{
	struct d2u *h = hv;
	struct usbdevfs_bulktransfer bt = { .ep = ep, .len = len, .timeout = timeout_ms, .data = buf };
	int r = ioctl(h->fd, USBDEVFS_BULK, &bt);
	return r < 0 ? -errno : r;
}

static void put_block(struct d2u *h, const unsigned char *b, uint32_t plen)
{
	uint32_t seq, kind = b[5], crc;
	memcpy(&seq, b + 8, 4);
	memcpy(&crc, b + 28, 4);
	if ((uint32_t)(kind == 0 && h->crc_hdr_only ? crc32(0, b, 28) : crc32(crc32(0, b, 28), b + 32, plen)) != crc) {
		h->st.bad_crc++;
		return;
	}
	h->st.blocks++;
	if (kind < 4)
		h->st.kind[kind]++;
	if (h->have_seq) {
		if (seq > h->st.next_seq)
			h->st.seq_gaps += seq - h->st.next_seq;
		else if (seq < h->st.next_seq)
			h->st.seq_back++;
	}
	h->have_seq = 1;
	if (seq + 1 > h->st.next_seq)
		h->st.next_seq = seq + 1;
	if (kind == 0)
		h->st.payload += plen;
	if (kind == 2)
		h->st.end_seen = 1;
	if (h->out && fwrite(b, 1, 32 + plen, h->out) != 32 + plen)
		h->st.write_errors++;
}

static void parse(struct d2u *h)
{
	size_t pos = 0;
	while (h->stage_n - pos >= 32) {
		const unsigned char *b = h->stage + pos;
		uint32_t plen;
		size_t step;
		if (memcmp(b, "DPS2", 4)) {
			h->st.bad_magic_512++;
			pos += 512;
			continue;
		}
		memcpy(&plen, b + 24, 4);
		if (plen > 1u << 20) {
			h->st.bad_magic_512++;
			pos += 512;
			continue;
		}
		step = (32 + plen + 511) & ~(size_t)511;
		if (h->stage_n - pos < step)
			break;
		put_block(h, b, plen);
		pos += step;
	}
	if (pos > h->stage_n)
		pos = h->stage_n;
	memmove(h->stage, h->stage + pos, h->stage_n - pos);
	h->stage_n -= pos;
}

static void *rx_thread(void *arg)
{
	struct d2u *h = arg;
	while (!h->stop) {
		struct usbdevfs_urb *u = NULL;
		if (ioctl(h->fd, USBDEVFS_REAPURB, &u) < 0) {
			if (errno == EINTR)
				continue;
			h->st.last_errno = (uint32_t)errno;
			break;
		}
		int i = (int)(intptr_t)u->usercontext;
		if (u->status && u->status != -ENOENT && u->status != -ECONNRESET) {
			h->st.urb_errors++;
			h->st.last_errno = (uint32_t)-u->status;
		}
		if (u->actual_length > 0) {
			double t = now_s();
			if (!h->st.t_first)
				h->st.t_first = t;
			h->st.t_last = t;
			h->st.bytes_in += (uint64_t)u->actual_length;
			if (h->stage_n + (size_t)u->actual_length > h->stage_cap) {
				h->st.bad_magic_512++;          /* cannot happen: stage holds a URB + one block */
				h->stage_n = 0;
			}
			memcpy(h->stage + h->stage_n, h->bufs[i], (size_t)u->actual_length);
			h->stage_n += (size_t)u->actual_length;
			parse(h);
		}
		if (h->stop)
			break;
		u->actual_length = 0;
		u->status = 0;
		if (ioctl(h->fd, USBDEVFS_SUBMITURB, u) < 0) {
			h->st.urb_errors++;
			h->st.last_errno = (uint32_t)errno;
		}
	}
	h->st.running = 0;
	return NULL;
}

/* Start receiving EP1 IN into out_path (.dps2; NULL = only count). */
int d2u_rx_start(void *hv, const char *out_path, int nurbs, unsigned urb_size)
{
	struct d2u *h = hv;
	unsigned caps = 0;
	if (h->st.running)
		return -EBUSY;
	memset(&h->st, 0, sizeof h->st);
	h->have_seq = 0;
	h->nurbs = nurbs > 0 ? nurbs : 32;
	h->urb_size = urb_size ? urb_size : 256 * 1024;
	h->stage_cap = h->urb_size + (1u << 20) + 1024;
	h->stage = malloc(h->stage_cap);
	h->stage_n = 0;
	h->urbs = calloc((size_t)h->nurbs, sizeof *h->urbs);
	h->bufs = calloc((size_t)h->nurbs, sizeof *h->bufs);
	if (!h->stage || !h->urbs || !h->bufs)
		return -ENOMEM;
	h->out = NULL;
	if (out_path && *out_path) {
		h->out = fopen(out_path, "wb");
		if (!h->out)
			return -errno;
		setvbuf(h->out, NULL, _IOFBF, 8 << 20);
	}
	ioctl(h->fd, USBDEVFS_GET_CAPABILITIES, &caps);
	h->mmap_ok = (caps & USBDEVFS_CAP_MMAP) != 0;
	for (int i = 0; i < h->nurbs; i++) {
		void *m = MAP_FAILED;
		if (h->mmap_ok)
			m = mmap(NULL, h->urb_size, PROT_READ | PROT_WRITE, MAP_SHARED, h->fd, 0);
		if (m == MAP_FAILED) {
			h->mmap_ok = 0;
			m = aligned_alloc(4096, h->urb_size);
		}
		h->bufs[i] = m;
		h->urbs[i].type = USBDEVFS_URB_TYPE_BULK;
		h->urbs[i].endpoint = 0x81;
		h->urbs[i].buffer = m;
		h->urbs[i].buffer_length = (int)h->urb_size;
		h->urbs[i].usercontext = (void *)(intptr_t)i;
		if (ioctl(h->fd, USBDEVFS_SUBMITURB, &h->urbs[i]) < 0)
			return -errno;
	}
	h->stop = 0;
	h->st.running = 1;
	if (pthread_create(&h->th, NULL, rx_thread, h)) {
		h->st.running = 0;
		return -EAGAIN;
	}
	return 0;
}

/* Before d2u_rx_start: 1 = data blocks are checked by their header CRC only (the stream was opened with arg3 bit 12). */
void d2u_set_crc_hdr_only(void *hv, int on) { ((struct d2u *)hv)->crc_hdr_only = on; }

void d2u_stats(void *hv, struct d2u_stats *out) { memcpy(out, &((struct d2u *)hv)->st, sizeof *out); }

int d2u_rx_stop(void *hv)
{
	struct d2u *h = hv;
	if (!h->urbs)
		return 0;
	h->stop = 1;
	for (int i = 0; i < h->nurbs; i++)
		ioctl(h->fd, USBDEVFS_DISCARDURB, &h->urbs[i]);
	pthread_join(h->th, NULL);
	for (int i = 0; i < h->nurbs; i++) {                 /* reap whatever is left */
		struct usbdevfs_urb *u = NULL;
		if (ioctl(h->fd, USBDEVFS_REAPURBNDELAY, &u) < 0)
			break;
	}
	for (int i = 0; i < h->nurbs; i++) {
		if (h->mmap_ok)
			munmap(h->bufs[i], h->urb_size);
		else
			free(h->bufs[i]);
	}
	free(h->bufs);
	free(h->urbs);
	free(h->stage);
	h->bufs = NULL;
	h->urbs = NULL;
	h->stage = NULL;
	if (h->out) {
		fclose(h->out);
		h->out = NULL;
	}
	return 0;
}

void d2u_close(void *hv)
{
	struct d2u *h = hv;
	unsigned ifn;
	if (!h)
		return;
	d2u_rx_stop(h);
	ifn = (unsigned)h->iface;
	ioctl(h->fd, USBDEVFS_RELEASEINTERFACE, &ifn);
	close(h->fd);
	free(h);
}

/* ---- offline: the same parser without a device (tests on the PC; replay of a captured EP1 byte stream) ----
 * d2u_offline(out) → handle; d2u_feed(h, bytes, n) runs the EP1 parser (512-padded DPS2 blocks, CRC check, .dps2 out);
 * d2u_offline_close(h) flushes and frees. d2u_set_crc_hdr_only / d2u_stats work on it. */
void *d2u_offline(const char *out_path)
{
	struct d2u *h = calloc(1, sizeof *h);
	if (!h)
		return NULL;
	h->fd = -1;
	h->stage_cap = (1u << 20) * 4u;
	h->stage = malloc(h->stage_cap);
	if (out_path && *out_path)
		h->out = fopen(out_path, "wb");
	if (!h->stage || (out_path && *out_path && !h->out)) {
		free(h->stage);
		free(h);
		return NULL;
	}
	return h;
}

int d2u_feed(void *hv, const unsigned char *b, unsigned n)
{
	struct d2u *h = hv;
	while (n) {
		size_t k = h->stage_cap - h->stage_n < n ? h->stage_cap - h->stage_n : n;
		if (!k)
			return -ENOSPC;
		memcpy(h->stage + h->stage_n, b, k);
		h->stage_n += k;
		h->st.bytes_in += k;
		b += k;
		n -= (unsigned)k;
		parse(h);
	}
	return 0;
}

void d2u_offline_close(void *hv)
{
	struct d2u *h = hv;
	if (!h)
		return;
	if (h->out)
		fclose(h->out);
	free(h->stage);
	free(h);
}

/* ---- .dps2 → .npy ----
 * codec 0: payload at byte offset first_sample (bits 8: u1; bits 32: u4 per word, offset = sample index × 4).
 * codec 1 (Rice on the CPU, whole packets per block): rice_decode(payload) at sample index first_sample.
 * codec 3 (Rice from the FPGA, packets cross blocks): payloads joined by byte offset into runs; each run decoded from its
 * first packet header (searched word by word after a gap); output samples appended (positions after a gap unknown → the
 * json lists runs and their sample counts). Writes an .npy (u1/u2/u4 for raw bits 8/16/32; duplicate blocks dropped) and returns samples written; <0 error.
 * info (json text, caller buffer) gets a short summary. */
struct blk { uint64_t first; uint32_t plen, kind, ns; long off; };

static int cmp_blk(const void *a, const void *b)
{
	const struct blk *x = a, *y = b;
	return x->first < y->first ? -1 : x->first > y->first;
}

static void npy_header(FILE *f, const char *descr, uint64_t n)
{
	char h[128];
	int k = snprintf(h, sizeof h, "{'descr': '%s', 'fortran_order': False, 'shape': (%llu,), }", descr, (unsigned long long)n);
	int tot = 10 + k + 1;
	int pad = (64 - tot % 64) % 64;
	unsigned char pre[10] = { 0x93, 'N', 'U', 'M', 'P', 'Y', 1, 0, 0, 0 };
	uint16_t hl = (uint16_t)(k + pad + 1);
	memcpy(pre + 8, &hl, 2);
	fseek(f, 0, SEEK_SET);
	fwrite(pre, 1, 10, f);
	fwrite(h, 1, (size_t)k, f);
	for (int i = 0; i < pad; i++)
		fputc(' ', f);
	fputc('\n', f);
}

/* ---- codec 3, one run (a stretch of blocks with contiguous stream offsets), decoded from its first packet header ---- */
#define RUN_THREADS 4
#define RK_CHUNK 32                     /* packets per decoder call */
#define RUN_WINDOW_BYTES ((size_t)256 << 20)    /* input bytes of runs decoded at the same time (output goes to files) */
struct runjob {
	const struct blk *bl;
	size_t i, j, len;
	int fd, bits, mid, fmt, last;
	FILE *of;                          /* output: the .npy itself for the first job of a window, else a hidden file next to it */
	size_t obytes, nrec;                /* obytes: samples as they go to the .npy (u1 for bits <= 8, else u2) */
	uint64_t (*rec)[4];                /* out: runs-file records, the sample index relative to the run */
	uint64_t samples;
	int bad, oom;                      /* oom: an allocation failed; the run's output is dropped (nothing of it in .npy/.runs) */
};

static void narrow8(uint8_t *restrict d, const uint16_t *restrict s, size_t n)   /* restrict: vectorised */
{
	for (size_t q = 0; q < n; q++)
		d[q] = (uint8_t)s[q];
}

static void *run_thread(void *arg)
{
	struct runjob *J = arg;
	const struct blk *bl = J->bl;
	size_t i = J->i, j = J->j, p = 0;
	int bits = J->bits, mid = J->mid, fmt = J->fmt;
	uint8_t *run = malloc(J->len + 8);
	uint16_t *o;
	uint8_t *ob = NULL;                                   /* staging of one chunk for fwrite */
	J->nrec = 0;
	J->rec = NULL;
	J->obytes = 0;
	J->samples = 0;
	J->bad = 0;
	J->oom = 0;
	if (!run) {
		J->oom = 1;
		return NULL;
	}
	for (size_t k = i; k < j; k++) {
		if (pread(J->fd, run + p, bl[k].plen, bl[k].off) != (ssize_t)bl[k].plen)
			break;
		p += bl[k].plen;
	}
	size_t s = bl[i].first == 0 ? 0 : (4 - (bl[i].first & 3)) & 3;   /* word boundary of the stream */
	size_t ocap = (size_t)RK_CHUNK * RK_PKT_MAX;           /* grown below for a packet bigger than that */
	uint64_t run_out = 0;
	int trusted = bl[i].first == 0;                       /* the stream start is a packet: no search there */
	o = malloc(ocap * sizeof *o);
	ob = malloc(ocap * 2);
	if (!o || !ob || !J->of)
		J->oom = 1;
	while (!J->oom && s + 8 <= p) {
		long err = 0, k;
		size_t used = 0, npk = 0;
		if (!trusted && !(rk_header(run + s, bits) && (fmt == 0 || (fmt == 2) == (run[s] == 0xA6)))) {
			s += 4;
			continue;
		}
		if (!trusted) {
			/* a candidate: accept if 2+ packets whose block numbers follow (rk_chained), or 1 packet ending cleanly at
			 * the end of the run (err 0, or -4: the packet after it is cut by the run end). Looked at with at most 2 packets
			 * first (T-028: before, every false header decoded the whole rest of the run — quadratic on flat signals). */
			k = rk_decode_n(run + s, (p - s) & ~(size_t)3, mid, o, ocap, &err, &used, &npk, 2);
			if (!((npk >= 2 && rk_chained(run + s, (p - s) & ~(size_t)3, bits, mid)) ||
			      (npk == 1 && (err == 0 || err == -4)))) {
				s += 4;
				continue;
			}
		}
		/* decode the piece from s in chunks of RK_CHUNK packets: the output buffer stays small (cache), nothing is decoded twice */
		size_t pos = s, pused = 0;
		uint64_t pk = 0;
		for (;;) {
			k = rk_decode_n(run + pos, (p - pos) & ~(size_t)3, mid, o, ocap, &err, &used, &npk, RK_CHUNK);
			while (err == -3 && !npk && ocap < (p - pos) * 128 + 65536) {   /* one packet bigger than the buffer (v1: no block count) */
				ocap *= 4;
				{
					uint16_t *no = realloc(o, ocap * sizeof *o);
					uint8_t *nb3 = no ? realloc(ob, ocap * 2) : NULL;
					if (no)
						o = no;
					if (nb3)
						ob = nb3;
					if (!no || !nb3) {
						J->oom = 1;
						goto out;
					}
				}
				k = rk_decode_n(run + pos, (p - pos) & ~(size_t)3, mid, o, ocap, &err, &used, &npk, RK_CHUNK);
			}
			if (k > 0) {
				size_t bps = bits > 8 ? 2 : 1, add = (size_t)k * bps;
				if (bits > 8)
					memcpy(ob, o, add);   /* little-endian host */
				else
					narrow8(ob, o, (size_t)k);
				if (fwrite(ob, 1, add, J->of) != add) {      /* disk full, ... */
					J->oom = 1;
					goto out;
				}
				J->obytes += add;
				pk += (uint64_t)k;
			}
			pos += used;
			pused += used;
			if ((err && err != -3) || (!err && npk < RK_CHUNK) || (err == -3 && !npk))
				break;
		}
		trusted = 0;
		if (pk) {
			if (J->nrec % 256 == 0)
			{
				uint64_t (*nr2)[4] = realloc(J->rec, (J->nrec + 256) * sizeof *J->rec);
				if (!nr2) {
					J->oom = 1;
					goto out;
				}
				J->rec = nr2;
			}
			J->rec[J->nrec][0] = bl[i].first + s;
			J->rec[J->nrec][1] = bl[i].first + s + pused;
			J->rec[J->nrec][2] = run_out;
			J->rec[J->nrec][3] = pk;
			J->nrec++;
		}
		run_out += pk;
		if (err == 0 || err == -4)
			break;                                    /* the run is decoded (-4: cut at its end) */
		J->bad = 1;                                   /* broken inside: look for the next header behind the good packets */
		s = pused ? pos : s + 4;
	}
out:
	J->samples = run_out;
	if (J->oom) {                                    /* out of memory: the whole run is dropped, and said so */
		J->obytes = 0;
		J->nrec = 0;
		J->samples = 0;
		J->bad = 1;
	}
	free(o);
	free(ob);
	free(run);
	return NULL;
}

long d2u_to_npy(const char *dps2_path, const char *npy_path, int codec, int bits, int mid, char *info, int info_cap)
{
	FILE *in = fopen(dps2_path, "rb"), *out;
	struct blk *bl = NULL;
	size_t nb = 0, cap = 0;
	unsigned char h[32];
	long off = 0;
	uint64_t total = 0, gaps = 0, runs = 0, bad_runs = 0, oom_total = 0;
	unsigned char *pay = NULL;
	size_t pay_cap = 0;

	if (!in)
		return -errno;
	while (fread(h, 1, 32, in) == 32) {
		uint32_t plen, kind = h[5], ns;
		uint64_t first;
		memcpy(&plen, h + 24, 4);
		memcpy(&first, h + 12, 8);
		memcpy(&ns, h + 20, 4);
		if (nb == cap) {
			cap = cap ? cap * 2 : 4096;
			struct blk *nbl = realloc(bl, cap * sizeof *bl);
			if (!nbl) {
				free(bl);
				fclose(in);
				return -ENOMEM;
			}
			bl = nbl;
		}
		bl[nb++] = (struct blk){ first, plen, kind, ns, off + 32 };
		off += 32 + (long)plen;
		fseek(in, plen, SEEK_CUR);
	}
	/* data blocks only, ordered by offset */
	size_t nd = 0;
	for (size_t i = 0; i < nb; i++)
		if (bl[i].kind == 0)
			bl[nd++] = bl[i];
		else if (bl[i].kind == 3)
			gaps++;
	qsort(bl, nd, sizeof *bl, cmp_blk);
	{                                           /* the same block twice (resend, repeat): keep one */
		size_t k = 0;
		for (size_t i = 0; i < nd; i++)
			if (!k || bl[i].first != bl[k - 1].first)
				bl[k++] = bl[i];
			else if (bl[i].plen > bl[k - 1].plen)
				bl[k - 1] = bl[i];
		nd = k;
	}
	/* codec 3: bits = B of the FPGA Rice stream (4..16) → |u1 for B <= 8, <u2 above; else bits = width 8/16/32 */
	const char *descr = codec == 3 ? (bits > 8 ? "<u2" : "|u1") : bits == 32 ? "<u4" : bits == 16 ? "<u2" : "|u1";
	unsigned bps = codec == 3 ? (bits > 8 ? 2 : 1) : bits == 32 ? 4 : bits == 16 ? 2 : 1;
	out = fopen(npy_path, "w+b");
	if (!out) {
		fclose(in);
		free(bl);
		return -errno;
	}
	npy_header(out, descr, 0);
	long data0 = ftell(out);
	if (codec == 0) {
		uint64_t end = 0;
		for (size_t i = 0; i < nd; i++) {
			if (pay_cap < bl[i].plen) {
				unsigned char *np = realloc(pay, bl[i].plen);
				if (!np) {
					oom_total++;
					break;
				}
				pay = np;
				pay_cap = bl[i].plen;
			}
			fseek(in, bl[i].off, SEEK_SET);
			if (fread(pay, 1, bl[i].plen, in) != bl[i].plen)
				break;
			uint64_t pos = bl[i].first * bps;
			fseek(out, data0 + (long)pos, SEEK_SET);
			fwrite(pay, 1, bl[i].plen, out);
			if (pos + bl[i].plen > end)
				end = pos + bl[i].plen;
		}
		total = end / bps;
		if (data0 + (long)end > ftell(out)) {                       /* holes at the end stay zero */
			fseek(out, data0 + (long)end - 1, SEEK_SET);
			fputc(0, out);
		}
	} else if (codec == 1) {
		uint64_t end = 0;
		size_t ocap = 1 << 22;
		uint8_t *o = malloc(ocap);
		if (!o)
			oom_total++;
		for (size_t i = 0; o && i < nd; i++) {
			if (pay_cap < bl[i].plen) {
				unsigned char *np = realloc(pay, bl[i].plen);
				if (!np) {
					oom_total++;
					break;
				}
				pay = np;
				pay_cap = bl[i].plen;
			}
			fseek(in, bl[i].off, SEEK_SET);
			if (fread(pay, 1, bl[i].plen, in) != bl[i].plen)
				break;
			long k = rice_decode(pay, bl[i].plen, mid, o, ocap);
			if (k < 0) {
				bad_runs++;
				continue;
			}
			fseek(out, data0 + (long)bl[i].first, SEEK_SET);
			fwrite(o, 1, (size_t)k, out);
			if (bl[i].first + (uint64_t)k > end)
				end = bl[i].first + (uint64_t)k;
		}
		free(o);
		total = end;
	} else {                                                  /* codec 3: FPGA byte stream, Rice v1 or v2 (rk_dec.c) */
		/* Format of the stream = header at byte 0 (0xA5 v1 / 0xA6 v2); after a gap only that one is searched (a v2 stream
		 * may hold 0xA5 words in its data). A candidate counts if from it at least 2 whole packets decode, or it decodes
		 * cleanly to the end of the run (one packet before the end / the cut); else the next word. After an error inside a
		 * run the search goes on behind the last good packet: the rest of the run is not dropped. */
		int fmt = 0;                                          /* 0 unknown (stream start not received), 1 v1, 2 v2 */
		/* NAME.npy.runs: one record per decoded piece — u64 stream byte of its first packet, u64 byte after its last whole
		 * packet, u64 index of its first sample in the .npy, u64 samples. The PC times the samples from it (flow.py: rate per
		 * piece, pauses at FPGA stream restarts); a piece boundary = data lost or broken there (sample count unknown). */
		char rp[4096];
		FILE *rf;
		snprintf(rp, sizeof rp, "%s.runs", npy_path);
		rf = fopen(rp, "wb");
		size_t i = 0;
		for (size_t q = 0; q < nd; q++)
			if (bl[q].first == 0 && bl[q].plen >= 2) {
				unsigned char b0[2];
				fseek(in, bl[q].off, SEEK_SET);
				if (fread(b0, 1, 2, in) == 2 && rk_header(b0, bits))
					fmt = b0[0] == 0xA6 ? 2 : 1;
				break;
			}
		fseek(out, data0, SEEK_SET);
		/* runs = stretches of blocks with contiguous byte offsets; each is decoded independently (T-028: several at once,
		 * RUN_THREADS in a window, results written in order). */
		size_t nr = 0, rcap = 0;
		struct runjob *jobs = NULL;
		uint64_t oom_runs = 0;
		while (i < nd) {
			size_t j = i + 1, len = bl[i].plen;
			while (j < nd && bl[j].first == bl[j - 1].first + bl[j - 1].plen)
				len += bl[j++].plen;
			if (nr == rcap) {
				struct runjob *nj = realloc(jobs, (rcap = rcap ? rcap * 2 : 64) * sizeof *jobs);
				if (!nj) {
					oom_runs++;                       /* the rest of the file is not converted, and it is said so */
					break;
				}
				jobs = nj;
			}
			jobs[nr++] = (struct runjob){ .bl = bl, .i = i, .j = j, .len = len, .fd = fileno(in), .bits = bits, .mid = mid,
			                              .fmt = fmt, .last = j >= nd };
			i = j;
		}
		runs = nr + (i < nd);
		long nthr = sysconf(_SC_NPROCESSORS_ONLN);
		if (nthr < 1)
			nthr = 1;
		if (nthr > RUN_THREADS)
			nthr = RUN_THREADS;
		char tp[4200];
		unsigned char *cp = malloc(1 << 20);
		for (size_t w = 0; w < nr;) {
			size_t we = w, bytes = 0;
			pthread_t th[RUN_THREADS];
			int started[RUN_THREADS] = { 0 };
			while (we < nr && (long)(we - w) < nthr && (we == w || bytes + jobs[we].len <= RUN_WINDOW_BYTES))
				bytes += jobs[we++].len;
			/* the first job of the window writes straight into the .npy (its place is known: `total`); the others write to
			 * hidden files next to it and are copied in order — memory per job is its input and one chunk, not its output */
			long pos0 = ftell(out);
			jobs[w].of = out;
			for (size_t q = w + 1; q < we; q++) {
				snprintf(tp, sizeof tp, "%s.tmp%zu", npy_path, q - w);
				jobs[q].of = fopen(tp, "w+b");
				if (jobs[q].of)
					unlink(tp);
			}
			for (size_t q = w + 1; q < we; q++)
				started[q - w] = !pthread_create(&th[q - w], NULL, run_thread, &jobs[q]);
			run_thread(&jobs[w]);
			for (size_t q = w + 1; q < we; q++) {
				if (started[q - w])
					pthread_join(th[q - w], NULL);
				else
					run_thread(&jobs[q]);
			}
			if (jobs[w].oom) {                        /* drop what it wrote */
				fflush(out);
				fseek(out, pos0, SEEK_SET);
			}
			for (size_t q = w; q < we; q++) {
				struct runjob *J = &jobs[q];
				if (q > w && J->of) {
					long cur = ftell(out);
					rewind(J->of);
					size_t got;
					while (!J->oom && J->obytes && cp && (got = fread(cp, 1, 1 << 20, J->of)) > 0)
						if (fwrite(cp, 1, got, out) != got)
							J->oom = 1;
					if (!cp)
						J->oom = 1;
					if (J->oom) {                     /* nothing of this run stays in .npy (bytes written so far are overwritten) */
						fflush(out);
						fseek(out, cur, SEEK_SET);
					}
				}
				if (q > w && J->of)
					fclose(J->of);
				if (J->oom) {
					J->obytes = 0;
					J->nrec = 0;
					J->samples = 0;
					J->bad = 1;
					oom_runs++;
				}
				for (size_t r = 0; r < J->nrec; r++) {
					uint64_t rec[4] = { J->rec[r][0], J->rec[r][1], total + J->rec[r][2], J->rec[r][3] };
					if (rf)
						fwrite(rec, sizeof rec, 1, rf);
				}
				if (J->bad || (!J->last && !J->samples))
					bad_runs++;
				total += J->samples;
				free(J->rec);
			}
			w = we;
		}
		free(cp);
		fflush(out);
		(void)!ftruncate(fileno(out), data0 + (long)(total * bps));   /* nothing past the samples that count */
		fseek(out, 0, SEEK_END);
		oom_total = oom_runs;
		free(jobs);
		if (rf)
			fclose(rf);
	}
	npy_header(out, descr, total);
	fclose(out);
	fclose(in);
	free(bl);
	free(pay);
	if (info && info_cap > 0)
		snprintf(info, (size_t)info_cap, "{\"blocks\":%zu,\"data_blocks\":%zu,\"gap_blocks\":%llu,\"runs\":%llu,"
		         "\"bad_runs\":%llu,\"samples\":%llu,\"oom\":%llu}", nb, nd, (unsigned long long)gaps, (unsigned long long)runs,
		         (unsigned long long)bad_runs, (unsigned long long)total, (unsigned long long)oom_total);
	return oom_total ? -ENOMEM : (long)total;
}

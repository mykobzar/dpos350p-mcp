/* Native UDP data path (Wi-Fi reception in C): one DPS2 block per datagram, received by a C thread
 * (recvmmsg), CRC-32 checked, duplicates dropped, appended to a .dps2 file (the same format as dps2usb.c, so d2u_to_npy
 * converts it). Missing block_seq are tracked here; Python only asks d2n_missing() for ranges ripe for STREAM_RESEND and
 * sends them over the control channel. A missing seq is resolved by its data block or by a kind 3 block with the same seq
 * (the device says it was overwritten). Built into _dps2usb.so (build_dps2usb.sh), wrapper: usbnative.UdpNative. */
#define _GNU_SOURCE
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

struct d2n_stats {                      /* layout mirrored in dpos2/usbnative.py */
	uint64_t bytes_in, datagrams, payload, blocks, bad_crc, bad_magic, short_dgram, duplicates, reordered;
	uint64_t kind[4];
	uint64_t resend_requests, resend_blocks_requested, resent_received, lost, kernel_drops, write_errors, other_stream;
	uint32_t high, end_seen, end_seq, missing_now, running, last_errno, rcvbuf, stream_id, restarts;
	double t_first, t_last, max_gap;    /* max_gap: longest pause between datagrams, s */
};

struct miss { uint32_t seq; int32_t tries; double t_seen, t_req; };   /* tries -1 = resolved, -2 = lost */

struct d2n {
	int sock, port;
	pthread_t th;
	volatile int stop;
	uint8_t (*bufs)[2048];                  /* BATCH datagram buffers */
	FILE *out;
	pthread_mutex_t mu;
	uint8_t *got;                       /* bitmap of received seq */
	uint32_t got_bits;
	int have_any;
	struct miss *m;                     /* ascending seq */
	size_t nm, mcap, mhead;             /* entries before mhead are all resolved/lost */
	uint32_t *lost;                     /* lost seq (for the json) */
	size_t nlost, lostcap;
	double reorder_wait, resend_timeout;
	int max_tries;
	struct d2n_stats st;
};

/* Pending missing seqs at most; a jump beyond that (> 4 Mi blocks ≈ 6 GB at 1428 B: a broken seq or a device restart
 * with a new numbering, never a real loss burst) is counted lost at once without listing the seqs and is not resent. */
#define MISS_MAX (4u << 20)
#define LOST_LIST_MAX (1u << 20)        /* lost seqs kept for the json; all are counted */
#define BATCH 64
#define DGRAM 2048

static double now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int got_test(struct d2n *h, uint32_t s) { return s < h->got_bits && (h->got[s >> 3] >> (s & 7) & 1); }

static int got_set(struct d2n *h, uint32_t s)
{
	if (s >= h->got_bits) {
		uint32_t nb = h->got_bits ? h->got_bits : 1u << 16;
		while (nb <= s && nb < 0x80000000u)
			nb *= 2;
		if (nb <= s)
			nb = 0xFFFFFFFFu;
		uint8_t *g = realloc(h->got, ((size_t)nb + 7) / 8);
		if (!g)
			return -1;
		memset(g + (h->got_bits + 7) / 8, 0, ((size_t)nb + 7) / 8 - (h->got_bits + 7) / 8);
		h->got = g;
		h->got_bits = nb;
	}
	h->got[s >> 3] |= (uint8_t)(1u << (s & 7));
	return 0;
}

static void lost_add(struct d2n *h, uint32_t s)
{
	h->st.lost++;
	if (h->nlost >= LOST_LIST_MAX)
		return;
	if (h->nlost == h->lostcap) {
		size_t c = h->lostcap ? h->lostcap * 2 : 1024;
		uint32_t *p = realloc(h->lost, c * sizeof *p);
		if (!p)
			return;
		h->lost = p;
		h->lostcap = c;
	}
	h->lost[h->nlost++] = s;
}

/* compact resolved entries at the head */
static void miss_trim(struct d2n *h)
{
	while (h->mhead < h->nm && h->m[h->mhead].tries < 0)
		h->mhead++;
	if (h->mhead > 4096 && h->mhead * 2 > h->nm) {
		memmove(h->m, h->m + h->mhead, (h->nm - h->mhead) * sizeof *h->m);
		h->nm -= h->mhead;
		h->mhead = 0;
	}
}

static void miss_add_range(struct d2n *h, uint32_t a, uint32_t b, double t)   /* [a, b) */
{
	for (uint32_t s = a; s < b; s++) {
		if (got_test(h, s))
			continue;
		if (h->nm - h->mhead >= MISS_MAX) {      /* absurd gap: count the rest lost without listing each */
			h->st.lost += b - s;
			return;
		}
		if (h->nm == h->mcap) {
			size_t c = h->mcap ? h->mcap * 2 : 4096;
			struct miss *p = realloc(h->m, c * sizeof *p);
			if (!p) {
				lost_add(h, s);
				continue;
			}
			h->m = p;
			h->mcap = c;
		}
		h->m[h->nm++] = (struct miss){ s, 0, t, 0 };
		h->st.missing_now++;
	}
}

static struct miss *miss_find(struct d2n *h, uint32_t s)
{
	size_t lo = h->mhead, hi = h->nm;
	while (lo < hi) {
		size_t mid = (lo + hi) / 2;
		if (h->m[mid].seq < s)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < h->nm && h->m[lo].seq == s ? &h->m[lo] : NULL;
}

static void on_block(struct d2n *h, const uint8_t *b, size_t len, double t)
{
	uint32_t plen, seq, crc, kind;
	if (len < 32 || memcmp(b, "DPS2", 4)) {
		h->st.bad_magic++;
		return;
	}
	memcpy(&plen, b + 24, 4);
	if (32 + (size_t)plen > len) {
		h->st.short_dgram++;
		return;
	}
	memcpy(&seq, b + 8, 4);
	memcpy(&crc, b + 28, 4);
	if ((uint32_t)crc32(crc32(0, b, 28), b + 32, plen) != crc) {
		h->st.bad_crc++;
		return;
	}
	kind = b[5];
	if (h->st.stream_id && b[4] != h->st.stream_id) {
		h->st.other_stream++;
		return;
	}
	pthread_mutex_lock(&h->mu);
	if (got_test(h, seq)) {
		/* A description block (kind 1) at seq 0 again after the stream went on: the device restarted the stream (app
		 * restart / reboot), numbering from 0 — its blocks fall on seqs we have and are dropped as duplicates. */
		if (kind == 1 && seq == 0 && h->st.high > 1)
			h->st.restarts++;
		h->st.duplicates++;
		pthread_mutex_unlock(&h->mu);
		return;
	}
	if (got_set(h, seq)) {
		h->st.write_errors++;
		pthread_mutex_unlock(&h->mu);
		return;
	}
	h->st.blocks++;
	if (kind < 4)
		h->st.kind[kind]++;
	if (kind == 0)
		h->st.payload += plen;
	if (kind == 2) {
		h->st.end_seen = 1;
		h->st.end_seq = seq;
	}
	if (!h->have_any) {
		h->have_any = 1;
		miss_add_range(h, 0, seq, t);                 /* blocks before the first one we saw */
		h->st.high = seq + 1;
	} else if (seq >= h->st.high) {
		miss_add_range(h, h->st.high, seq, t);
		h->st.high = seq + 1;
	} else {
		struct miss *m = miss_find(h, seq);
		h->st.reordered++;
		if (m && m->tries >= 0) {
			if (m->tries > 0)
				h->st.resent_received++;
			m->tries = -1;
			h->st.missing_now--;
		} else if (!m || m->tries == -2) {           /* arrived after we gave up (the entry may be trimmed already) */
			if (m)
				m->tries = -1;
			for (size_t i = 0; i < h->nlost; i++)
				if (h->lost[i] == seq) {
					h->lost[i] = h->lost[--h->nlost];
					if (h->st.lost)
						h->st.lost--;
					break;
				}
		}
		miss_trim(h);
	}
	pthread_mutex_unlock(&h->mu);
	if (h->out && fwrite(b, 1, 32 + plen, h->out) != 32 + plen)
		h->st.write_errors++;
}

static void *rx_thread(void *arg)
{
	struct d2n *h = arg;
	uint8_t (*bufs)[DGRAM] = h->bufs;
	struct mmsghdr msg[BATCH];
	struct iovec iov[BATCH];
	char ctl[BATCH][CMSG_SPACE(sizeof(uint32_t))];
	uint32_t drops_last = 0;
	int have_drops = 0;
	while (!h->stop) {
		for (int i = 0; i < BATCH; i++) {
			iov[i] = (struct iovec){ bufs[i], DGRAM };
			msg[i].msg_hdr = (struct msghdr){ .msg_iov = &iov[i], .msg_iovlen = 1, .msg_control = ctl[i],
			                                  .msg_controllen = sizeof ctl[i] };
			msg[i].msg_len = 0;
		}
		int n = recvmmsg(h->sock, msg, BATCH, MSG_WAITFORONE, NULL);
		if (n < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
				continue;
			h->st.last_errno = (uint32_t)errno;
			break;
		}
		double t = now_s();
		if (h->st.t_last && t - h->st.t_last > h->st.max_gap)
			h->st.max_gap = t - h->st.t_last;
		if (!h->st.t_first)
			h->st.t_first = t;
		h->st.t_last = t;
		for (int i = 0; i < n; i++) {
			h->st.datagrams++;
			h->st.bytes_in += msg[i].msg_len;
			for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg[i].msg_hdr); c; c = CMSG_NXTHDR(&msg[i].msg_hdr, c))
				if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SO_RXQ_OVFL) {
					uint32_t d;
					memcpy(&d, CMSG_DATA(c), 4);
					if (have_drops && d > drops_last)
						h->st.kernel_drops += d - drops_last;
					drops_last = d;
					have_drops = 1;
				}
			on_block(h, bufs[i], msg[i].msg_len, t);
		}
	}
	h->st.running = 0;
	return NULL;
}

/* Bind UDP port (0 = any), start receiving into out_path (.dps2; NULL = only count). stream_id 0 = any (else blocks of
 * other streams are counted and dropped). → handle or NULL (errno). */
void *d2n_open(int port, int rcvbuf, const char *out_path, double reorder_wait, double resend_timeout, int max_tries,
               int stream_id)
{
	struct d2n *h = calloc(1, sizeof *h);
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = INADDR_ANY };
	socklen_t al = sizeof a;
	struct timeval tv = { 0, 50000 };
	int one = 1, e, got_rb = 0;
	socklen_t rl = sizeof got_rb;
	if (!h)
		return NULL;
	h->sock = -1;
	h->bufs = malloc((size_t)BATCH * DGRAM);
	h->sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (h->sock < 0 || !h->bufs)
		goto fail;
	/* FORCE passes net.core.rmem_max only with CAP_NET_ADMIN; otherwise the plain request (capped) */
	if (setsockopt(h->sock, SOL_SOCKET, SO_RCVBUFFORCE, &rcvbuf, sizeof rcvbuf) < 0)
		setsockopt(h->sock, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
	getsockopt(h->sock, SOL_SOCKET, SO_RCVBUF, &got_rb, &rl);
	h->st.rcvbuf = (uint32_t)got_rb;
	h->st.stream_id = (uint32_t)stream_id & 0xFF;
	setsockopt(h->sock, SOL_SOCKET, SO_RXQ_OVFL, &one, sizeof one);
	setsockopt(h->sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	if (bind(h->sock, (struct sockaddr *)&a, sizeof a) < 0 || getsockname(h->sock, (struct sockaddr *)&a, &al) < 0)
		goto fail;
	h->port = ntohs(a.sin_port);
	if (out_path) {
		h->out = fopen(out_path, "wb");
		if (!h->out)
			goto fail;
		setvbuf(h->out, NULL, _IOFBF, 1 << 20);
	}
	pthread_mutex_init(&h->mu, NULL);
	h->reorder_wait = reorder_wait;
	h->resend_timeout = resend_timeout;
	h->max_tries = max_tries;
	h->st.running = 1;
	if ((e = pthread_create(&h->th, NULL, rx_thread, h))) {
		errno = e;
		goto fail;
	}
	return h;
fail:
	e = errno;
	if (h->sock >= 0)
		close(h->sock);
	if (h->out)
		fclose(h->out);
	free(h->bufs);
	free(h);
	errno = e;
	return NULL;
}

int d2n_port(void *hv) { return ((struct d2n *)hv)->port; }

/* Stream id from the STREAM_OPEN reply (if it differs from the one given to d2n_open). */
void d2n_set_stream(void *hv, int stream_id) { ((struct d2n *)hv)->st.stream_id = (uint32_t)stream_id & 0xFF; }

/* Received everything up to the end block (or nothing is missing yet). */
int d2n_complete(void *hv)
{
	struct d2n *h = hv;
	int c;
	pthread_mutex_lock(&h->mu);
	c = h->st.end_seen && h->st.missing_now == 0;
	pthread_mutex_unlock(&h->mu);
	return c;
}

void d2n_stats(void *hv, struct d2n_stats *out)
{
	struct d2n *h = hv;
	pthread_mutex_lock(&h->mu);
	memcpy(out, &h->st, sizeof *out);
	pthread_mutex_unlock(&h->mu);
}

/* The device has issued n blocks (STREAM_CLOSE/STAT next_seq): the tail after high is missing too. */
void d2n_expect(void *hv, uint32_t n)
{
	struct d2n *h = hv;
	pthread_mutex_lock(&h->mu);
	if (n > h->st.high) {
		miss_add_range(h, h->st.high, n, now_s());
		h->st.high = n;
		h->have_any = 1;
	}
	pthread_mutex_unlock(&h->mu);
}

/* Ranges (first, count) ripe for STREAM_RESEND, at most max_pairs; marks them requested. Seqs past max_tries → lost.
 * Without a control channel (no_resend) ripe seqs are lost after resend_timeout. → number of pairs. */
int d2n_missing(void *hv, uint32_t *pairs, int max_pairs, int no_resend)
{
	struct d2n *h = hv;
	double t = now_s();
	int np = 0;
	uint64_t asked = 0;
	pthread_mutex_lock(&h->mu);
	for (size_t i = h->mhead; i < h->nm; i++) {
		struct miss *m = &h->m[i];
		if (m->tries < 0 || t - m->t_seen < h->reorder_wait)
			continue;
		if (m->tries && t - m->t_req < h->resend_timeout)
			continue;
		if (no_resend || m->tries >= h->max_tries) {
			if (no_resend && t - m->t_seen < h->resend_timeout)
				continue;
			m->tries = -2;
			h->st.missing_now--;
			lost_add(h, m->seq);
			continue;
		}
		if (np && pairs[2 * (np - 1)] + pairs[2 * (np - 1) + 1] == m->seq)
			pairs[2 * (np - 1) + 1]++;
		else if (np < max_pairs) {
			pairs[2 * np] = m->seq;
			pairs[2 * np + 1] = 1;
			np++;
		} else
			continue;                                 /* next call */
		m->tries++;
		m->t_req = t;
		asked++;
	}
	miss_trim(h);
	if (asked) {
		h->st.resend_requests++;
		h->st.resend_blocks_requested += asked;
	}
	pthread_mutex_unlock(&h->mu);
	return np;
}

/* All still missing → lost (end of recording). */
void d2n_give_up(void *hv)
{
	struct d2n *h = hv;
	pthread_mutex_lock(&h->mu);
	for (size_t i = h->mhead; i < h->nm; i++)
		if (h->m[i].tries >= 0) {
			h->m[i].tries = -2;
			h->st.missing_now--;
			lost_add(h, h->m[i].seq);
		}
	miss_trim(h);
	pthread_mutex_unlock(&h->mu);
}

/* Lost seq list (unsorted) → count copied. */
int d2n_lost(void *hv, uint32_t *out, int max)
{
	struct d2n *h = hv;
	int n;
	pthread_mutex_lock(&h->mu);
	n = (int)(h->nlost < (size_t)max ? h->nlost : (size_t)max);
	memcpy(out, h->lost, (size_t)n * 4);
	pthread_mutex_unlock(&h->mu);
	return n;
}

void d2n_close(void *hv)
{
	struct d2n *h = hv;
	if (!h)
		return;
	h->stop = 1;
	pthread_join(h->th, NULL);
	close(h->sock);
	if (h->out)
		fclose(h->out);
	pthread_mutex_destroy(&h->mu);
	free(h->bufs);
	free(h->got);
	free(h->m);
	free(h->lost);
	free(h);
}

/* P-9 C14: the real core/usb_musb.c on x86 — EP1 data jobs with the USB interrupt (line 103) that starts the next job at the
 * inner-DMA end, against a model of the controller (registers: regxform.py makes every access a call here).
 *  - The handler preempts the main loop at RANDOM instruction points: a second thread sends SIGUSR1 to the main thread; the
 *    signal handler moves the world (the inner DMA reads 512-byte packets from memory as the PC takes them) and, as the GIC
 *    would, delivers the interrupt (calls the registered handler) unless the CPU is masked (irq_lock / CPSR.I flag). An
 *    interrupt pending while masked is delivered at unlock. Level line: delivered again while asserted (storm counted).
 *  - Line asserted = line on && (IDMA_INTS & IDMA_INTE & 1 || INTRUSB & INTRUSBE || INTRTX & INTRTXE || INTRRX & INTRRXE).
 *  - The producer (main loop) queues jobs as the users of the queue do: series_stream.c (512-byte head from a small ring +
 *    the frame body without copy), stream.c (zero-copy blocks whose 32-byte header goes in place over the last 32 bytes of
 *    the block before: usb_data_send_hp; short marks; the ZLP at the end; usb_data_left tail wait), frees the memory of a job
 *    by its ticket and overwrites it at once (a DMA read after "done" shows as a wrong hash on the PC side). Every 10 ms of
 *    model time it is busy 1.5 ms (an ESP exchange: no usb_poll, no service) — the cause of C-14 (finding G1).
 *  - The PC side: the bytes of every job the DMA started (hash per job) and each ZLP, in order; compared with the queue.
 * Cases (argv[1]): irq, poll (no line: the driver as before), reset (bus reset mid-job), unplug (suspend + PC gone mid-job,
 * the stream's gone check drops the queue), csi (CSI ring attach/detach closing CPU IRQs under the USB), storm (EP0 flags
 * raised all the time), stall (PC stops reading: unstick after 2 s). One JSON line on stdout. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <pthread.h>
#include <time.h>
#include <sys/mman.h>
#include "hw.h"

/* ---------------- model state ---------------- */
#define UB 0x01C19000u
static u8 usbm[0x600];                     /* the USB block, byte addressed (non-indexed registers) */
static u8 ixm[16][0x20];                   /* indexed registers 0x80..0x9F per endpoint */
static struct { u32 a, v; } oth[128];      /* any other register: plain words */
static u32 noth;
static volatile u64 now = 24000000;        /* 24 MHz ticks */
static volatile u32 ints_sh, iu_sh, itx_sh, irx_sh;
static volatile u32 tx1_mode;              /* EP1 TXCSR mode bits as written */
static volatile int in_isr, in_model, sig_pending, cpu_masked = 1, line_on, have_line = 1;
static volatile u32 cpu_users;
static irq_fn handler;
static volatile u32 deliveries, storms, delivered_masked_bad;

/* the inner DMA */
#define PKT_TICKS 273u                     /* 512 B at ~45 MB/s */
static volatile int m_dma_on, pc_reading = 1, cfg_keep_bit31;
static volatile u32 stop_after;
static volatile u32 inject_at_end;           /* raise this INTRUSB bit at the next job end (with its DMA_INTS: one interrupt, both) */              /* the bus going: the DMA still moves this many packets (the FIFO), then stands */
static volatile u32 m_dma_addr, m_dma_bc, m_dma_len;
static volatile u64 m_dma_next;
static volatile u64 m_dma_busy_ticks, m_dma_idle_wait_ticks, t_mark;
static volatile u32 m_dma_mode_bad, m_dma_bad_addr;

/* PC side: one record per job started (hash of what the DMA read) and per ZLP */
#define MAXR 400000
struct rec { u32 len, hash, zlp, done; };
static struct rec *pcr;
static volatile u32 npc;
static u32 h_cur;

/* producer's expectation, in queue order */
static struct rec *exr;
static u32 nex;

/* checks on the bus going */
static volatile int bus_going;              /* reset / suspend latched, not yet re-configured */
static volatile u32 starts_while_going;

static u32 fnv(u32 h, const u8 *p, u32 n) { for (u32 i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u; return h; }
#define FNV0 2166136261u

static u8 *mem_lo, *mem_hi;                 /* the producer's memory (mmap at MEM_POOL0_LO) */

static void world(void);
static void deliver(void);

/* ---------------- registers ---------------- */
static u32 *other(u32 a)
{
	for (u32 i = 0; i < noth; i++)
		if (oth[i].a == a)
			return &oth[i].v;
	if (noth >= 128)
		abort();
	oth[noth].a = a;
	oth[noth].v = 0;
	return &oth[noth++].v;
}
static u8 *usb_ptr(u32 a)
{
	u32 o = a - UB;
	if (o >= 0x80 && o < 0xA0)
		return &ixm[usbm[0x42] & 15][o - 0x80];
	return &usbm[o];
}
static int is_usb(u32 a) { return a >= UB && a < UB + 0x600; }
#define O_INTRTX 0x44
#define O_INTRRX 0x46
#define O_INTRUSB 0x4C
#define O_INTS   0x504
#define O_INTE   0x500
#define O_CFG    0x540
#define O_ADDR   0x544
#define O_BC     0x548
#define O_TXCSR  0x82
#define O_POWER  0x40

static int asserted(void)
{
	u32 te = usbm[0x48] | usbm[0x49] << 8, re = usbm[0x4A] | usbm[0x4B] << 8;
	return line_on && handler && ((ints_sh & usbm[O_INTE] & 1) || (iu_sh & usbm[0x50]) || (itx_sh & te) || (irx_sh & re));
}

static u32 rd(u32 a, u32 sz)
{
	u32 o = a - UB, v = 0;
	if (!is_usb(a)) {
		u32 w = *other(a & ~3u);
		return (w >> 8 * (a & 3)) & (sz == 4 ? 0xffffffffu : (1u << 8 * sz) - 1);
	}
	switch (o) {
	case O_INTS: return ints_sh;
	case O_INTRUSB: return iu_sh;
	case O_INTRTX: return itx_sh;
	case O_INTRRX: return irx_sh;
	case O_BC: return m_dma_on ? m_dma_bc : *(u32 *)&usbm[O_BC];
	case O_CFG: {
		u32 c = *(u32 *)&usbm[O_CFG];
		return m_dma_on ? c : (cfg_keep_bit31 ? c : c & 0x7fffffffu);
	}
	case O_POWER: return usbm[O_POWER] | 0x10;   /* HSMODE */
	}
	if (o == O_TXCSR && (usbm[0x42] & 15) == 1 && sz == 2)
		return tx1_mode | (m_dma_on ? 0x0002u : 0);  /* FIFONOTEMPTY while the DMA feeds it */
	u8 *p = usb_ptr(a);
	for (u32 i = 0; i < sz; i++)
		v |= (u32)p[i] << 8 * i;
	return v;
}

static void m_dma_start(void)
{
	m_dma_addr = *(u32 *)&usbm[O_ADDR];
	m_dma_len = m_dma_bc = *(u32 *)&usbm[O_BC];
	if ((tx1_mode & 0x1400) != 0x1400)
		m_dma_mode_bad++;                          /* EP1 not in DMA mode: on the device the job would never move */
	if (bus_going && in_isr)
		starts_while_going++;                    /* the handler started a job though the bus was going */
	m_dma_on = 1;
	m_dma_next = now + PKT_TICKS;
	h_cur = FNV0;
	if (npc < MAXR) {
		pcr[npc].len = m_dma_len;
		pcr[npc].zlp = pcr[npc].done = 0;
		pcr[npc].hash = 0;
	}
	npc++;
}

static void wr(u32 a, u32 sz, u32 v)
{
	u32 o = a - UB;
	if (!is_usb(a)) {
		u32 *w = other(a & ~3u), sh = 8 * (a & 3), m = sz == 4 ? 0xffffffffu : ((1u << 8 * sz) - 1) << sh;
		*w = (*w & ~m) | ((v << sh) & m);
		return;
	}
	switch (o) {
	case O_INTS: ints_sh &= ~v; return;
	case O_INTRUSB: iu_sh &= ~v; return;
	case O_INTRTX: itx_sh &= ~v; return;
	case O_INTRRX: irx_sh &= ~v; return;
	case O_CFG:
		*(u32 *)&usbm[O_CFG] = v;
		if (v >> 31) {
			if (!m_dma_on)
				m_dma_start();
		} else if (m_dma_on) {
			m_dma_on = 0;                          /* stopped mid-job (job_reset) */
		}
		return;
	}
	if (o == O_TXCSR && (usbm[0x42] & 15) == 1 && sz == 2) {
		if ((v & 1) && !(v & 0x1000) && !m_dma_on && npc < MAXR) {   /* TxPktRdy, FIFO empty, not DMA: a ZLP */
			pcr[npc].zlp = 1; pcr[npc].len = 0; pcr[npc].hash = 0; pcr[npc].done = 1;
			npc++;
		}
		tx1_mode = v & (0x2000 | 0x8000 | 0x1000 | 0x0400);
		return;
	}
	u8 *p = usb_ptr(a);
	for (u32 i = 0; i < sz; i++)
		p[i] = (u8)(v >> 8 * i);
}

static void tick(void);
static void main_access(void)
{
	in_model++;
	now += 2;
	world();
	in_model--;
}
static void after_access(void)
{
	if (!in_isr && !in_model && sig_pending) {
		sig_pending = 0;
		tick();
	}
}
u8 hw_rd8(u32 a) { u32 v; if (!in_isr) main_access(); v = rd(a, 1); after_access(); return (u8)v; }
u16 hw_rd16(u32 a) { u32 v; if (!in_isr) main_access(); v = rd(a, 2); after_access(); return (u16)v; }
u32 hw_rd32(u32 a) { u32 v; if (!in_isr) main_access(); v = rd(a, 4); after_access(); return v; }
void hw_wr8(u32 a, u32 v) { if (!in_isr) main_access(); in_model++; wr(a, 1, v); in_model--; after_access(); }
void hw_wr16(u32 a, u32 v) { if (!in_isr) main_access(); in_model++; wr(a, 2, v); in_model--; after_access(); }
void hw_wr32(u32 a, u32 v) { if (!in_isr) main_access(); in_model++; wr(a, 4, v); in_model--; after_access(); }

/* ---------------- the world: the DMA moves packets ---------------- */
static volatile u64 w_last, wait_ticks;
static volatile u32 job_head, job_tail, job_on, job_dma;   /* the driver's (usb_musb.c), seen by the world */
static void world(void)
{
	/* DMA idle while a job waits (queued, or ended and not yet booked) — what C-14 loses (finding G1) */
	if (!m_dma_on && job_head != job_tail && pc_reading && !bus_going)
		wait_ticks += now - w_last;
	w_last = now;
	while (m_dma_on && pc_reading && now >= m_dma_next) {
		u8 *p = (u8 *)(unsigned long)m_dma_addr;
		if (p < mem_lo || p + 512 > mem_hi)
			m_dma_bad_addr++;
		else
			h_cur = fnv(h_cur, p, 512);
		m_dma_addr += 512;
		m_dma_bc -= 512;
		m_dma_busy_ticks += PKT_TICKS;
		m_dma_next += PKT_TICKS;
		if (stop_after && !--stop_after)
			pc_reading = 0;
		if (!m_dma_bc) {
			m_dma_on = 0;
			if (inject_at_end) {
				iu_sh |= inject_at_end;
				inject_at_end = 0;
				pc_reading = 0;
			}
			if (npc - 1 < MAXR) {
				pcr[npc - 1].hash = h_cur;
				pcr[npc - 1].done = 1;
			}
			ints_sh |= 1;
		}
	}
	if (m_dma_on && !pc_reading)
		m_dma_next = now + PKT_TICKS;
}

/* ---------------- GIC + CPU ---------------- */
void irq_register(u32 id, irq_fn fn) { if (id == 103) handler = fn; }
void irq_enable(u32 id) { if (id == 103) line_on = 1; if (!cpu_masked && !in_isr) deliver(); }
void irq_disable(u32 id) { if (id == 103) line_on = 0; }
int irq_line_level(u32 id) { if (id == 103 && have_line) { line_on = 0; return 1; } return 0; }
int irq_cpu_is_open(void) { return !cpu_masked; }
static void deliver(void)                   /* the CPU takes the IRQ (masked inside, as in IRQ mode); level: again */
{
	u32 n = 0;
	int m = cpu_masked;
	if (in_isr)
		return;
	in_model++;
	cpu_masked = 1;
	while (asserted()) {
		in_isr = 1;
		deliveries++;
		handler();
		in_isr = 0;
		if (++n > 1000) {
			storms++;
			break;
		}
	}
	cpu_masked = m;
	in_model--;
}
u32 irq_lock(void) { u32 m = cpu_masked ? IRQ_LOCK_WAS_MASKED : 0; cpu_masked = 1; return m; }
void irq_unlock(u32 c)
{
	if (c & IRQ_LOCK_WAS_MASKED)
		return;
	cpu_masked = 0;
	if (!in_isr)
		deliver();
}
void irq_cpu_use(u32 user, int on)
{
	cpu_masked = 1;
	if (on)
		cpu_users |= user;
	else
		cpu_users &= ~user;
	if (cpu_users) {
		cpu_masked = 0;
		deliver();
	}
}
static void tick(void)                      /* a moment of the world; the interrupt if the CPU takes it */
{
	in_model++;
	world();
	in_model--;
	if (!cpu_masked)
		deliver();
}
static void on_sig(int s)
{
	(void)s;
	if (in_isr || in_model) {
		sig_pending = 1;
		return;
	}
	tick();
}

/* ---------------- the rest of hw.h ---------------- */
u64 time_ticks(void) { if (!in_isr) main_access(); after_access(); return now; }
u32 time_us(void) { return (u32)(time_ticks() / 24u); }
u32 time_ms(void) { return (u32)(time_ticks() / 24000u); }
void delay_us(u32 us) { now += (u64)us * 24u; tick(); }
void dcache_clean(const void *p, u32 len) { (void)p; (void)len; }
void dcache_invalidate(void *p, u32 len) { (void)p; (void)len; }
void *mem_alloc(u32 size, u32 align) { (void)size; (void)align; return 0; }

/* ---------------- the driver ---------------- */
#define acct drv_acct                      /* (unistd.h has an acct()) */
#include "usb_musb.c"

/* ---------------- the producer ---------------- */
static u32 rs = 0x12345678u;
static u32 rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
#define MEM_BYTES (8u << 20)
/* memory: FIFO allocator over [mem_lo, mem_hi): regions freed in queue order (jobs end in order) */
static u32 a_head, a_tail;                  /* byte offsets, monotonic */
struct own { u32 ticket, off, len; };
static struct own owns[4096];
static u32 o_h, o_t;
static u32 freed_bytes, scribbles;
static void *alloc(u32 n)                   /* n multiple of 512; contiguous */
{
	u32 h = a_head % MEM_BYTES;
	if (h + n > MEM_BYTES) {                /* skip the end: a filler region freed with the next ticket */
		u32 skip = MEM_BYTES - h;
		if (a_head + skip + n - a_tail > MEM_BYTES)
			return 0;
		a_head += skip;
		owns[o_h % 4096] = (struct own){ usb_data_queued(), h, skip };
		o_h++;
		h = 0;
	}
	if (a_head + n - a_tail > MEM_BYTES)
		return 0;
	a_head += n;
	return mem_lo + h;
}
static void own_add(u32 ticket, void *p, u32 n) { owns[o_h % 4096] = (struct own){ ticket, (u32)((u8 *)p - mem_lo), n }; o_h++; }
static void reclaim(void)
{
	while (o_t != o_h && (s32)(usb_data_done() - owns[o_t % 4096].ticket) >= 0) {
		struct own *w = &owns[o_t % 4096];
		memset(mem_lo + w->off, 0xA5 ^ (u8)o_t, w->len);   /* reused at once: a late DMA read is a wrong hash */
		scribbles++;
		a_tail += w->len;
		freed_bytes += w->len;
		o_t++;
	}
}
static void fill(u8 *p, u32 n) { for (u32 i = 0; i < n; i += 4) { u32 v = rnd(); memcpy(p + i, &v, 4); } }
static int expect(const u8 *p, u32 n, const u8 *hdr)
{
	u32 h = FNV0;
	if (nex >= MAXR)
		return 0;
	if (hdr) {
		h = fnv(h, hdr, 32);
		h = fnv(h, p + 32, n - 32);
	} else {
		h = fnv(h, p, n);
	}
	exr[nex].len = n; exr[nex].hash = h; exr[nex].zlp = n == 0; exr[nex].done = 0;
	nex++;
	return 1;
}

static u32 polls, services;
static void main_poll(void) { usb_poll(); polls++; reclaim(); }
static u64 next_busy;
static void esp_busy(void)                  /* every 10 ms of model time: 1.5 ms without the USB (finding G1) */
{
	if (now < next_busy)
		return;
	next_busy = now + 240000u;
	for (u32 i = 0; i < 75; i++) {          /* 1.5 ms in steps of 20 µs; the world goes on, interrupts may come */
		now += 480;
		tick();
	}
}

/* one frame of a producer; 0 = no room now */
static int produce(int kind)
{
	if (!usb_ready() || bus_going || usb_data_space() < 8)
		return 0;
	if (kind == 0) {                        /* series_stream.c: head 512 (copy, its own memory) + body without copy */
		u32 n = 512u * (1 + rnd() % 94);
		u8 *g = alloc(512), *d;
		if (!g)
			return 0;
		fill(g, 512);
		d = alloc(n);
		if (!d) {
			a_head -= 512;                  /* give the head back */
			return 0;
		}
		fill(d, n);
		if (!usb_data_send(g, 512))
			return 0;
		expect(g, 512, 0);
		own_add(usb_data_queued(), g, 512);
		if (!usb_data_send_nc(d, n))
			return 0;
		expect(d, n, 0);
		own_add(usb_data_queued(), d, n);
		return 1;
	}
	if (kind == 1) {                        /* stream.c zero copy: blocks of one frame, header in place over the block before */
		u32 nb = 2 + rnd() % 5, L = 512u * (2 + rnd() % 40), tot = L + (nb - 1) * (L - 32);
		u32 tot_al = (tot + 511) & ~511u;
		u8 *f = alloc(tot_al), *p;
		if (!f)
			return 0;
		fill(f, tot_al);
		p = f;
		if (!usb_data_send_nc(p, L))
			return 0;
		expect(p, L, 0);
		for (u32 k = 1; k < nb; k++) {
			u8 h[32];
			p += L - 32;
			fill(h, 32);
			if (!usb_data_send_hp(p, L, h))
				return 0;
			expect(p, L, h);
		}
		own_add(usb_data_queued(), f, tot_al);
		return 1;
	}
	if (kind == 2) {                        /* short marks (stream.c kind-3 blocks, marks): ≤ 2048 */
		u32 n = 512u * (1 + rnd() % 4);
		u8 *m = alloc(n);
		if (!m)
			return 0;
		fill(m, n);
		if (!usb_data_send(m, n))
			return 0;
		expect(m, n, 0);
		own_add(usb_data_queued(), m, n);
		return 1;
	}
	return 0;
}

static void enumerate(void)                 /* the host: bus reset taken, SET_CONFIGURATION 1 */
{
	u8 s[8] = { 0, 9, 1, 0, 0, 0, 0, 0 };
	ep0_setup(s);
	bus_going = 0;
	pc_reading = 1;
}

static void *sender(void *arg)
{
	pthread_t m = *(pthread_t *)arg;
	u32 r = 0x9E3779B9u;
	for (;;) {
		struct timespec ts;
		r ^= r << 13; r ^= r >> 17; r ^= r << 5;
		ts.tv_sec = 0;
		ts.tv_nsec = 2000 + r % 20000;
		nanosleep(&ts, 0);
		pthread_kill(m, SIGUSR1);
	}
	return 0;
}

static u32 mismatch, mism_at = ~0u;
static void compare(u32 e0, u32 p0, u32 n)
{
	for (u32 i = 0; i < n; i++) {
		struct rec *e = &exr[e0 + i], *r = &pcr[p0 + i];
		if (e->zlp != r->zlp || e->len != r->len || (!e->zlp && (!r->done || e->hash != r->hash))) {
			if (mism_at == ~0u)
				mism_at = e0 + i;
			mismatch++;
		}
	}
}

int main(int argc, char **argv)
{
	const char *cs = argc > 1 ? argv[1] : "irq";
	u32 jobs_goal = argc > 2 ? (u32)atoi(argv[2]) : 60000, seed = argc > 3 ? (u32)atoi(argv[3]) : 1;
	int c_poll = !strcmp(cs, "poll"), c_reset = !strcmp(cs, "reset"), c_unplug = !strcmp(cs, "unplug"),
	    c_csi = !strcmp(cs, "csi"), c_storm = !strcmp(cs, "storm"), c_stall = !strcmp(cs, "stall");
	u32 resets = 0, unplugs = 0, drops = 0, csi_toggles = 0, gone_jobs_lost = 0, seg_ok = 0, segs = 0, stall_drops = 0;
	u32 bad_after_drop = 0, line_after_idle = 0, cpu_after_idle = 0, users_after_idle = 0, parked_left = 0;
	pthread_t me = pthread_self(), th;
	struct sigaction sa;

	rs ^= seed * 2654435761u;
	pcr = calloc(MAXR, sizeof *pcr);
	exr = calloc(MAXR, sizeof *exr);
	mem_lo = mmap((void *)(unsigned long)MEM_POOL0_LO, MEM_BYTES, PROT_READ | PROT_WRITE,
	              MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (mem_lo != (u8 *)(unsigned long)MEM_POOL0_LO)
		return 2;
	mem_hi = mem_lo + MEM_BYTES;
	have_line = !c_poll;
	cfg_keep_bit31 = seed & 1;

	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_sig;
	sigaction(SIGUSR1, &sa, 0);

	if (usb_init(USB_INIT_PHY_NONE) != 0)
		return 3;
	enumerate();
	if (!st.configured || mps != 512)
		return 4;
	pthread_create(&th, 0, sender, &me);

	u32 seg_e0 = 0, seg_p0 = 0;              /* the current segment (after the last drop): exr / pcr indices */
	u64 t_event = now + 24000u * (50 + rnd() % 200);
	u64 t_last_csi = now;
	int stalled = 0, gone = 0;
	t_mark = now;
	u64 busy0 = 0;
	while (nex < jobs_goal) {
		int kind = rnd() % 10 < 6 ? 0 : (rnd() % 3 ? 1 : 2);
		main_poll();
		if (rnd() % 4)
			produce(kind);
		if (rnd() % 3 == 0) {
			usb_data_service();
			services++;
		}
		if (rnd() % 50 == 0) {              /* stream.c usb_tail_wait: spin on usb_data_left */
			u32 t0 = time_us();
			while (usb_data_left() && usb_data_left() <= 64 * 47u && time_us() - t0 < 100)
				;
			usb_data_service();
		}
		esp_busy();
		now += 24u * (rnd() % 40);           /* the rest of the loop (battery, touch, events) */
		tick();
		if (c_storm && rnd() % 3 == 0)
			itx_sh |= 1;                     /* EP0 traffic all the time */
		if (c_csi && now - t_last_csi > 24000u * (1 + rnd() % 20)) {   /* the CSI ring starts / stops under the USB */
			t_last_csi = now;
			if (rnd() & 1) {                 /* csi_irq_attach */
				cpu_masked = 1; cpu_users |= IRQ_USER_CSI; cpu_masked = 0; deliver();
			} else {                         /* csi_irq_detach: irq_off for everyone */
				cpu_masked = 1; cpu_users &= ~IRQ_USER_CSI;
			}
			csi_toggles++;
		}
		if ((c_reset || c_unplug) && now >= t_event && !bus_going) {
			bus_going = 1;
			if (rnd() & 1) {                 /* at the end of the running job: the handler sees the end and the bus going */
				inject_at_end = c_reset ? IU_RESET : IU_SUSPEND;
				for (u64 t0 = now; inject_at_end && now - t0 < 24000u * 20;) {
					now += 24;
					tick();
				}
				if (inject_at_end) {         /* no job ended: as below */
					iu_sh |= inject_at_end;
					inject_at_end = 0;
					pc_reading = 0;
				}
			} else {
				stop_after = rnd() % 4;      /* 0: at once; else a few packets more (the FIFO takes them) */
				if (!stop_after)
					pc_reading = 0;
				iu_sh |= c_reset ? IU_RESET : IU_SUSPEND;
			}
			if (c_reset)
				resets++;
			else
				unplugs++;
			t_event = now + 24000u * (20 + rnd() % 30);
			gone = 1;
		}
		if (gone && !bus_going)
			gone = 0;
		if (c_unplug && bus_going && !usb_ready() && !usb_data_idle()) {   /* series_stream.c gone check → usb_data_drop */
			usb_data_drop();
			drops++;
		}
		if (bus_going && (c_reset ? !st.configured : 1) && now >= t_event) {   /* the drop is done: compare the segment */
			reclaim();
			if (!usb_data_idle() || usb_data_done() != usb_data_queued() || m_dma_on)
				bad_after_drop++;
			/* what reached the PC: a prefix of the queue (the job cut by the bus going is not "done") */
			u32 got = npc - seg_p0, full = 0;
			for (u32 i = 0; i < got && pcr[seg_p0 + i].done; i++)
				full++;
			compare(seg_e0, seg_p0, full);
			gone_jobs_lost += (nex - seg_e0) - full;
			segs++;
			seg_ok += mismatch == 0;
			if (c_unplug) {                  /* the cable back: resume, then the host re-enumerates */
				iu_sh |= IU_RESUME;
				main_poll();
				iu_sh |= IU_RESET;
				main_poll();
			}
			enumerate();
			main_poll();
			seg_e0 = nex;
			seg_p0 = npc;
			t_event = now + 24000u * (50 + rnd() % 200);
		}
		if (c_stall && !stalled && nex > jobs_goal / 2) {
			stalled = 1;
			pc_reading = 0;
			u64 t0 = now;
			while (now - t0 < 24000000u * 3u) {   /* 3 s: the 2 s rule of usb_data_unstick */
				main_poll();
				now += 24000u;
				tick();
				if (usb_data_unstick())
					stall_drops++;
			}
			reclaim();
			if (!usb_data_idle() || usb_data_done() != usb_data_queued() || m_dma_on)
				bad_after_drop++;
			u32 got = npc - seg_p0, full = 0;
			for (u32 i = 0; i < got && pcr[seg_p0 + i].done; i++)
				full++;
			compare(seg_e0, seg_p0, full);
			pc_reading = 1;
			main_poll();                     /* ep1_dirty flush */
			seg_e0 = nex;
			seg_p0 = npc;
		}
		(void)busy0;
	}
	/* the end: a ZLP (stream.c), then drain */
	if (usb_data_send(0, 0))
		expect(0, 0, 0);
	for (u64 t0 = now; !usb_data_idle() && now - t0 < 24000000u * 5u;) {
		main_poll();
		now += 240;
		tick();
	}
	main_poll();
	main_poll();
	reclaim();
	line_after_idle = line_on;
	cpu_after_idle = !cpu_masked;
	users_after_idle = cpu_users;
	parked_left = irq_parked;
	if (npc - seg_p0 != nex - seg_e0)
		mismatch++;
	else
		compare(seg_e0, seg_p0, nex - seg_e0);
	u64 span = now - t_mark;
	printf("{\"case\":\"%s\",\"seed\":%u,\"jobs\":%u,\"pc\":%u,\"mismatch\":%u,\"mism_at\":%d,\"m_dma_mode_bad\":%u,"
	       "\"m_dma_bad_addr\":%u,\"starts_while_going\":%u,\"storms\":%u,\"deliveries\":%u,\"irq_n\":%u,\"irq_jobs\":%u,"
	       "\"irq_parks\":%u,\"polls\":%u,\"services\":%u,\"busy_frac\":%.4f,\"wait_frac\":%.4f,\"idle_us\":%u,\"late_us\":%u,"
	       "\"resets\":%u,\"unplugs\":%u,\"drops\":%u,\"segs\":%u,\"seg_ok\":%u,\"lost_at_gone\":%u,\"bad_after_drop\":%u,"
	       "\"stall_drops\":%u,\"csi_toggles\":%u,\"line_after_idle\":%u,\"cpu_open_after_idle\":%u,\"users_after_idle\":%u,"
	       "\"parked_left\":%u,\"queued\":%u,\"done\":%u,\"scribbles\":%u,\"data_tx_bytes\":%u}\n",
	       cs, seed, nex, npc, mismatch, mism_at == ~0u ? -1 : (int)mism_at, m_dma_mode_bad, m_dma_bad_addr, starts_while_going,
	       storms, deliveries, irq_n, irq_jobs, irq_parks, polls, services, (double)m_dma_busy_ticks / (double)span,
	       (double)wait_ticks / (double)(m_dma_busy_ticks + 1),
	       usb_data_idle_us(), usb_data_late_us(), resets, unplugs, drops, segs, seg_ok, gone_jobs_lost, bad_after_drop,
	       stall_drops, csi_toggles, line_after_idle, cpu_after_idle, users_after_idle, parked_left, usb_data_queued(),
	       usb_data_done(), scribbles, st.data_tx_bytes);
	return 0;
}

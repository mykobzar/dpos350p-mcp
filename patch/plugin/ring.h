/* Task D1 of dpos350p/docs/24_dev_plan.md: receive ring buffer between the USB interrupt and the main loop.
 * One writer (the receive function called from the USB interrupt) moves `head`, one reader (poll() in the main loop)
 * moves `tail`. Both are free-running u32 counters; used = head - tail. The CPU has one core, so a compiler/memory
 * barrier between copying the bytes and moving the counter is enough. If a packet does not fit, the part that fits is
 * kept and `overflow` counts the dropped bytes.
 * The same file is compiled for the device (ARM) and for the PC tests (x86, host/tests/test_ring.py). */
#pragma once

#ifndef RING_SIZE
#define RING_SIZE 8192u                 /* power of two */
#endif
#define RING_MASK (RING_SIZE - 1u)

#if defined(__arm__)
#define RING_BARRIER() __asm__ volatile("dmb" : : : "memory")
#else
#define RING_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif

struct ring {
	volatile unsigned int head;         /* written only by ring_put (interrupt) */
	volatile unsigned int tail;         /* written only by ring_get (main loop) */
	unsigned int overflow;              /* bytes dropped because the ring was full */
	unsigned char buf[RING_SIZE];
};

static inline unsigned int ring_used(const struct ring *r)
{
	return r->head - r->tail;
}

/* Interrupt side: copy up to len bytes in, return how many were stored. */
static inline unsigned int ring_put(struct ring *r, const unsigned char *src, unsigned int len)
{
	unsigned int head = r->head, room = RING_SIZE - (head - r->tail), n = len < room ? len : room, i;

	for (i = 0; i < n; i++)
		r->buf[(head + i) & RING_MASK] = src[i];
	r->overflow += len - n;
	RING_BARRIER();                     /* bytes are in place before the reader can see them */
	r->head = head + n;
	return n;
}

/* Main-loop side: copy up to max bytes out, return how many. */
static inline unsigned int ring_get(struct ring *r, unsigned char *dst, unsigned int max)
{
	unsigned int tail = r->tail, used = r->head - tail, n = max < used ? max : used, i;

	RING_BARRIER();                     /* read the bytes only after seeing the new head */
	for (i = 0; i < n; i++)
		dst[i] = r->buf[(tail + i) & RING_MASK];
	RING_BARRIER();                     /* finished reading before the writer may reuse the space */
	r->tail = tail + n;
	return n;
}

/* R4-g. faad2 wrapper for DAB+ (see aac_dab.h).
   Protection (item 1 of the rework): faad2 does not check malloc → when the arena runs out, aac_malloc does not return NULL but jumps
   (__builtin_longjmp — no libc, on ARM and PC) back here; the decoder is marked unusable until the next aac_dab_open
   (where the arena is cleared). The decoder's own stack has a canary at the bottom, checked after every call. */
#include "aac_dab.h"
#include "neaacdec.h"

static NeAACDecHandle dec;
static int dead;                      /* 0 — usable; otherwise an AAC_DAB_E_* code — until the next open */
static void *jb[5];                   /* __builtin_setjmp buffer */

/* The decoder's own stack: faad2 has large stack frames (sbrDecodeSingleFramePS 41 KB, ps_decode 25.7 KB,
   single_lfe_channel_element 22.9 KB — the mono SBR+PS chain ≈ 95 KB), while the app stack is 64 KB (common/app/core/app.ld).
   NeAACDecDecode is called on the static aac_stack (AAC_STACK_SIZE), the caller's stack does not grow.
   A7 — ARM asm; PC x86-64 — x86 asm (for the canary check); AAC_NO_OWN_STACK (ASan build) — direct call. */
#if (defined(__arm__) || defined(__x86_64__)) && !defined(AAC_NO_OWN_STACK)
#define OWN_STACK 1
static uint8_t aac_stack[AAC_STACK_SIZE] __attribute__((aligned(16)));
static uint32_t stack_lim = AAC_STACK_SIZE;          /* working part: [SIZE − lim, SIZE); smaller — test only */
#define CANARY_WORD 0x5AC3A7E1u

#if defined(__arm__)
/* fn(arg) on a stack with top top (AAPCS: r0 fn, r1 arg, r2 top; r4 holds the previous sp) */
__attribute__((naked, noinline)) static void call_on_stack(void (*fn)(void *) __attribute__((unused)),
		void *arg __attribute__((unused)), void *top __attribute__((unused)))
{
	__asm__ volatile(
		"push {r4, lr}\n\t"
		"mov r4, sp\n\t"
		"mov sp, r2\n\t"
		"mov r3, r0\n\t"
		"mov r0, r1\n\t"
		"blx r3\n\t"
		"mov sp, r4\n\t"
		"pop {r4, pc}\n\t");
}
#else
/* SysV x86-64: rdi fn, rsi arg, rdx top (16-byte aligned); rbp holds the previous rsp */
__attribute__((naked, noinline)) static void call_on_stack(void (*fn)(void *) __attribute__((unused)),
		void *arg __attribute__((unused)), void *top __attribute__((unused)))
{
	__asm__ volatile(
		"push %rbp\n\t"
		"mov %rsp, %rbp\n\t"
		"mov %rdx, %rsp\n\t"
		"mov %rdi, %rax\n\t"
		"mov %rsi, %rdi\n\t"
		"call *%rax\n\t"
		"mov %rbp, %rsp\n\t"
		"pop %rbp\n\t"
		"ret\n\t");
}
#endif

static uint32_t *canary(void) { return (uint32_t *)(void *)(aac_stack + AAC_STACK_SIZE - stack_lim); }

static int canary_ok(void)
{
	const uint32_t *c = canary();
	for (uint32_t i = 0; i < AAC_STACK_CANARY / 4; i++)
		if (c[i] != CANARY_WORD)
			return 0;
	return 1;
}

void aac_dab_test_stack_limit(uint32_t bytes)
{
	stack_lim = bytes >= 2 * AAC_STACK_CANARY && bytes <= AAC_STACK_SIZE ? bytes & ~15u : AAC_STACK_SIZE;
}
#else
void aac_dab_test_stack_limit(uint32_t bytes)
{
	(void)bytes;
}
#endif

uint32_t aac_dab_stack_used(void)
{
#ifdef OWN_STACK
	uint32_t base = AAC_STACK_SIZE - stack_lim, i = base + AAC_STACK_CANARY;
	if (!canary_ok())
		return stack_lim;
	while (i < AAC_STACK_SIZE && aac_stack[i] == 0xA5)
		i++;
	return AAC_STACK_SIZE - i;
#else
	return 0;
#endif
}

int aac_dab_status(void)
{
	return dead ? dead : dec ? 0 : AAC_DAB_E_CLOSED;
}

typedef struct {
	const uint8_t *au;
	int len;
	NeAACDecFrameInfo fi;
	void *pcm;
	int jumped;
} job_t;

/* __builtin_setjmp and __builtin_longjmp — in different functions (gcc requirement); the jump comes from aac_malloc */
__attribute__((noinline)) static void decode_job(void *p)
{
	job_t *j = p;
	if (__builtin_setjmp(jb)) {
		aac_arena_set_jmp(0);
		j->jumped = 1;
		return;
	}
	aac_arena_set_jmp(jb);
	j->pcm = NeAACDecDecode(dec, &j->fi, (unsigned char *)(uintptr_t)j->au, (unsigned long)j->len);
	aac_arena_set_jmp(0);
}

typedef struct {
	unsigned char cfg[8];
	int len;
	unsigned long rate;
	unsigned char ch;
	int r;
} open_job_t;

__attribute__((noinline)) static void open_job(open_job_t *o)
{
	if (__builtin_setjmp(jb)) {
		aac_arena_set_jmp(0);
		o->r = AAC_DAB_E_ARENA;
		return;
	}
	aac_arena_set_jmp(jb);
	dec = NeAACDecOpen();
	if (!dec) {
		o->r = -2;
	} else {
		NeAACDecConfigurationPtr c = NeAACDecGetCurrentConfiguration(dec);
		c->outputFormat = FAAD_FMT_16BIT;
		c->downMatrix = 0;
		NeAACDecSetConfiguration(dec, c);
		if ((signed char)NeAACDecInit2(dec, o->cfg, (unsigned long)o->len, &o->rate, &o->ch) < 0)  /* char: unsigned on ARM */
			o->r = -3;
	}
	aac_arena_set_jmp(0);
}

void aac_dab_close(void)
{
	if (dec && !dead)
		NeAACDecClose(dec);     /* after the jump the faad2 structures are incomplete — do not touch them, only reset the arena */
	dec = 0;
	dead = 0;
	aac_arena_reset();
}

int aac_dab_open(const uint8_t *asc, int asc_len, aac_dab_info_t *info)
{
	open_job_t o = { {0}, asc_len, 0, 0, 0 };
	aac_dab_close();
	info->rate = info->channels = info->sbr = info->ps = 0;
	info->error = 0;
	info->samples = 0;
#ifdef OWN_STACK
	for (uint32_t i = 0; i < AAC_STACK_SIZE; i++)
		aac_stack[i] = 0xA5;                    /* marker for aac_dab_stack_used() */
	for (uint32_t i = 0; i < AAC_STACK_CANARY / 4; i++)
		canary()[i] = CANARY_WORD;
#endif
	if (asc_len < 2 || asc_len > (int)sizeof o.cfg)
		return -1;
	for (int i = 0; i < asc_len; i++)
		o.cfg[i] = asc[i];
	open_job(&o);
	if (o.r) {
		dead = o.r == AAC_DAB_E_ARENA ? AAC_DAB_E_ARENA : 0;
		aac_dab_close();                         /* on E_ARENA close does not call NeAACDecClose */
		return o.r;
	}
	info->rate = (uint32_t)o.rate;
	info->channels = o.ch;
	return 0;
}

const int16_t *aac_dab_decode(const uint8_t *au, int len, aac_dab_info_t *info)
{
	info->samples = 0;
	if (dead || !dec) {
		info->error = (uint8_t)(dead ? AAC_DAB_E_DEAD : AAC_DAB_E_CLOSED);
		return 0;
	}
	if (len <= 0) {
		info->error = 0;
		return 0;
	}
	job_t j = { au, len, { 0 }, 0, 0 };
#ifdef OWN_STACK
	call_on_stack(decode_job, &j, aac_stack + AAC_STACK_SIZE);
	if (!canary_ok()) {
		dead = AAC_DAB_E_STACK;
		info->error = AAC_DAB_E_STACK;
		return 0;
	}
#else
	decode_job(&j);
#endif
	if (j.jumped) {
		dead = AAC_DAB_E_ARENA;
		info->error = AAC_DAB_E_ARENA;
		return 0;
	}
	NeAACDecFrameInfo fi = j.fi;
	void *pcm = j.pcm;
	info->error = fi.error;
	info->samples = (uint32_t)fi.samples;
	info->sbr = fi.sbr != 0;
	info->ps = fi.ps != 0;
	if (fi.error || !pcm || !fi.samples)
		return 0;
	info->rate = (uint32_t)fi.samplerate;
	info->channels = fi.channels;
	return (const int16_t *)pcm;
}

/* Identification and button-lock functions of the new loader, built for the PC against the model of the FPGA design's service part
 * (C1-A, item 3; test-list row "signature against the loader code"; R-40).
 *
 * The REAL loader code runs: mcpscope/loader/src/pe_bus.c and fpga_id.c (read only; included as in
 * loader.c:80-81 — #include into one translation unit). Substitutions — those provided by pe_bus.c itself (pe_bus.h:4-11):
 *   REG32(a)        — the host_regs array (PIO page 0x01C20800…0x01C20BFF);
 *   PE_BARRIER()    — after each port E register write: the model (svcmodel.py) parses the write and recomputes the pins;
 *   PE_DELAY_US(us) — model time;
 *   PE_HANDOVER()   — as on the device in loader 2.4.0 (loader.c:81, L4.1-A): only the stock firmware direction
 *                     byte 0x42e68d18 = 0 (FW_FPGA_DIR_VAR); the stock firmware function fpga_bus_dir_in
 *                     (PE_CFG1 write) is no longer called by loader 2.4.0 — PE_CFG1 is left by pe_release (D as inputs).
 *                     F1.1-S: before 2.4.0 this was a substitute for fpga_bus_dir_in (also PE_CFG1 = 0).
 * Register reads come from the array; the model puts the input levels there after each write and each pause. A write that
 * did not pass through PE_BARRIER is seen by the model as "two registers changed at once" (checked in ldrharness.py). */
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

u32 host_regs[0x100];                                  /* 0x01C20800…0x01C20BFF */
#define REG32(a) (host_regs[(((u32)(a)) - 0x01C20800u) / 4u])
typedef void (*cb_void)(void);
typedef void (*cb_u32)(u32);
static cb_void cb_sync;
static cb_u32 cb_delay;
u8 host_stock_dir_var;                                 /* 0x42e68d18 of the stock firmware */
u32 host_n_handover;

static void host_handover(void)                        /* loader.c:81: (REG8(FW_FPGA_DIR_VAR) = 0) — port E is not written */
{
	host_stock_dir_var = 0;
	host_n_handover++;
}

#define PE_BARRIER() cb_sync()
#define PE_DELAY_US(us) cb_delay((u32)(us))
#define PE_HANDOVER() host_handover()
#include "pe_bus.c"
#include "fpga_id.c"

void h_set_cb(cb_void s, cb_u32 d)
{
	cb_sync = s;
	cb_delay = d;
}

void h_reset_static(void)                              /* static state of the files after load */
{
	pe_d_out = 0;
	host_n_handover = 0;
}

/* out: id[8], sig[8], kind, why, build, map */
static void put(const struct fid *f, u8 *id, u8 *sig, int *r)
{
	u32 i;

	for (i = 0; i < 8; i++) {
		id[i] = f->id[i];
		sig[i] = f->sig[i];
	}
	r[0] = f->kind;
	r[1] = f->why;
	r[2] = (int)f->build;
	r[3] = (int)f->map;
}

void h_identify(u8 *id, u8 *sig, int *r)
{
	struct fid f;

	fid_identify(&f);
	put(&f, id, sig, r);
}

int h_check_design(u32 want, u8 *id, u8 *sig, int *r)
{
	struct fid f;
	int rc = fid_check_design(&f, want);

	put(&f, id, sig, r);
	return rc;
}

int h_kind_now(void) { return fid_kind_now(); }
int h_lock_set(u32 want) { return fid_lock_set(want); }
int h_lock_clear(void) { return fid_lock_clear(); }
int h_charge(void) { return fid_charge_flag(); }       /* 2.4.0: former name fid_charge_flag_s9 (fpga_id.c:135-147) */
int h_power_off(void) { return fid_power_off_s9(); }
int h_power_off_stock(void) { return fid_power_off_stock(); }         /* 2.4.0: stock form, one address byte 0x03 */
int h_power_off_stock_a16(void) { return fid_power_off_stock_a16(); } /* 2.4.0: 0x01 to 0x0003 with two address bytes */
int h_regr(u32 a, u8 *d, u32 n) { return pe_session_regr(a, d, n); }

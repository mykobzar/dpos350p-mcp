/* P-8 B3: what the app knows about the FPGA design load and calibration (design.h struct design_env) — read only:
 * the loader info block (bootinfo.h), the FPGA design calibration file in memory (cal.h), applied by the receiver (rxcal.h). On the PC
 * this file is replaced by the model (scen/model/c1model.c). The device calibration file <chip>_DEVICE.cal is not passed to the app → state 0. */
#include "design.h"
#include "bootinfo.h"
#include "cal.h"
#include "rxcal.h"
#include "fpga_cmds.h"

struct sec_h { u16 type, version; u32 len; };            /* as in cal.c */

extern u32 c1_tb_ksps(void);                              /* fpga_cmds.c */

static u32 uc16(u32 uc) { return (uc & 0xffffu) ? (uc & 0xffffu) : ((uc >> 24) | ((uc >> 8) & 0xff00u)); }   /* as fpga_cmds.c */

void c1_design_env(struct design_env *e)
{
	const struct bootinfo *b = bootinfo();
	const struct cal_hdr *h;
	u32 t, hz;

	memset(e, 0, sizeof *e);
	e->rate_ksps = c1_tb_ksps();
	hz = e->rate_ksps * 1000u;
	if (b && (b->flags & BI_F_FPGA_LOADED) && b->fpga_image_len) {
		e->img_loaded = 1;
		e->img_build = uc16(b->fpga_jtag_usercode);
		e->img_len = b->fpga_image_len;
		e->img_crc = b->fpga_image_crc;
	}
	e->cal[0].state = (u8)cal_state();
	h = cal_header();
	if (!h)
		return;
	e->cal[0].id = h->crc;
	for (t = CAL_TIMING; t <= CAL_LANES; t++) {          /* section "valid for the current frequency": the exact frequency or "any"; with no frequency — any */
		u32 r = cal_section_rate((u16)t, hz);
		int rate_typed = t == CAL_TIMING || t == CAL_BUSCORR || t == CAL_LUT || t == CAL_METRICS || t == CAL_RXDELAY || t == CAL_PCLK ||
		                 t == CAL_LANES;
		if (rate_typed ? (r != CAL_ANY && (r == 0 || (hz && r == hz))) : cal_has_type((u16)t))
			e->cal[0].have |= 1u << t;
	}
	if (rxcal_applied_ksps()) {                            /* the app applied section 8 itself (rxcal.c); the app writes other sections to the FPGA design differently — not listed */
		e->cal[0].apply = 1;
		e->cal[0].done |= 1u << CAL_RXDELAY;
	}
	{                                                      /* exact frequencies of the section-8 entries of the FPGA design file ("only on an exact match") */
		const u8 *f = (const u8 *)h;
		u32 pos = CAL_HDR_SIZE, i;
		for (i = 0; i < h->n_sections; i++) {
			const struct sec_h *s = (const struct sec_h *)(f + pos);
			const u8 *pl = f + pos + sizeof *s;
			pos += sizeof *s + ((s->len + 3u) & ~3u);
			if (s->type != CAL_RXDELAY || s->version != 1 || s->len < sizeof(struct cal_rxdelay))
				continue;
			u32 r = *(const u32 *)pl;
			if (!r)
				e->rx_any = 1;
			else if (e->rx_n < DESIGN_RX_MAX)
				e->rx_ksps[e->rx_n++] = r / 1000u;
		}
	}
}

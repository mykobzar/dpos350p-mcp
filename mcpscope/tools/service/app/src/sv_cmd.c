/* proto_cmd() of "Service": the commands of sv_cmd.h and no others. */
#include "proto.h"
#include "sv_cmd.h"
#include "sv_app.h"

static sv_app *app;

void sv_cmd_init(sv_app *a)
{
	app = a;
}

static void put16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put32(u8 *p, u32 v) { put16(p, v); put16(p + 2, v >> 16); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

/* host/dposlib/proto.py Info: '<BBHII I16sII HHHBB IIII', 64 bytes */
static void get_info(struct cmd_result *r)
{
	u8 *o = r->out;

	memset(o, 0, 64);
	o[0] = PROTO_MAJOR;
	o[1] = PROTO_MINOR;
	put16(o + 2, MAX_REQ);
	put32(o + 4, MAX_RESP);
	put32(o + 8, SV_CAP_NOR_READ);
	put32(o + 12, 0x00010000u);                 /* app version 1.0 */
	memcpy(o + 16, "SERVICE", 7);
	put16(o + 40, 1022);
	put16(o + 42, 600);
	put16(o + 44, 0x7fc);
	o[46] = 1;                                  /* RGB565 */
	o[47] = 2;                                  /* channels */
	r->out_len = 64;
}

int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	int st, k;

	if (!app)
		return E_STATE;
	switch (cmd) {
	case C_GET_INFO:
		get_info(r);
		return OK;
	case SV_C_NOR_READ:
		if (n != 8)
			return E_BAD_LEN;
		st = sv_app_nor_read(app, get32(p), get32(p + 4), r->out);
		if (st == OK)
			r->out_len = get32(p + 4);
		return st;
	case SV_C_INFO:
	case SV_C_REPORT:
		k = sv_app_json(app, cmd == SV_C_REPORT, (char *)r->out, MAX_RESP);
		if (k < 0)
			return E_INTERNAL;
		r->out_len = (u32)k;
		return OK;
	case SV_C_RESULT:
		if (n != 1)
			return E_BAD_LEN;
		if (p[0] > 1)
			return E_BAD_ARG;
		return sv_app_result(app, p[0]);
	default:
		return E_UNKNOWN_CMD;
	}
}

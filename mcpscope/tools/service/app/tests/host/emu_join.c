/* The app's screens (sv_app.c) over the real nor.c, bkdisk.c, checks.c, nor_wr.c and calrestore.c of the models: test_join.py. */
#include "sv_app.h"
#include "proto.h"

static sv_app app;
static struct sv_in in;
static int act_n[3];

static int stock(void) { return 1; }

void j_start(u8 *image, u32 cap, u8 *chunk, const u32 *sid)
{
	struct sv_env env = { stock, "mcpscope-ldr60", sid, image, cap, chunk };

	in.batt_mv = 3900, in.batt_pct = 80;
	sv_app_init(&app, &env, time_ms());
}
int j_step(void)
{
	int a;

	in.now_ms = time_ms();
	a = sv_app_step(&app, &in);
	act_n[a]++;
	return a;
}
void j_touch(int down, int x, int y) { in.down = (u8)down, in.x = (u16)x, in.y = (u16)y; }
int j_state(void) { return app.s.page * 100 + app.s.step; }
int j_err(void) { return app.s.err; }
int j_job(void) { return app.job; }
int j_acts(int a) { return act_n[a]; }
int j_ready(void) { return app.s.can_restore; }
int j_files(void) { return app.s.nfiles; }
int j_warn(int i) { return app.s.file[i].other_fw; }
int j_writing(void) { return !sv_app_may_switch_off(&app); }

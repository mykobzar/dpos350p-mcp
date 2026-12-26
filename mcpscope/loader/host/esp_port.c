/* L2-S: port and environment of the channel to the ESP module (src/ldr_esp.c) in the adapter host/files.c — for end-to-end loader tests
 * (channel, on-screen question, files and APP_DELETE together, on the L0-B disk model). Included by host/files.c after ldr_esp.c.
 * The ESP module is a separate compilation unit with mod_* functions (like host/esp_mod.c of L2-A):
 *  - libl1ldr.so (tests L1…L3, L2-B) — host/esp_stubmod.c: a frame-level ESP module stub (DSU1 receive state, set
 *    by the test — like the former L2-B stub host/esp_stub.c, but behind the real channel);
 *  - libl2int.so (L2-S end-to-end tests, tests/test_l2int.py) — host/esp_mod.c of L2-A: the REAL upd_logic.c and cfg_logic.c
 *    of ESP module 0.14.2 unchanged, behind the reply window model.
 * Time: the loader sees a single count — l0_tick (the model's FW_TICK_MS); channel waits (es_port_delay_us) advance both the ESP module and
 * l0_tick; before each entry into the loader the ESP module goes through the time by which l0_tick moved ahead outside exchanges (ep_sync). Check S-7 (per the loader spec, NOR access vs. the ESP module window) — as in
 * host/esp_host.c: at every point where the loader could access NOR (environment call, return of a command and of a menu tick),
 * the ESP module model is asked whether the window is open or will open (count ep.c7). There is no loader logic here. */

void mod_advance(int64_t us);
int64_t mod_now(void);
void mod_tx(const uint8_t *data, uint32_t n);
void mod_miso(uint8_t *out, uint32_t n);
int mod_window_risk(void);

static struct {
	u32 c7, c7_where, wipes, seq, sub_us, tx_frames, apply_frames;
	u32 rst_frames;                        /* 3.1.0: frames 11 op 5 "reset" that went out onto the bus */
	u32 last_free, want_nor;               /* menu tick: NOR free at the action point; an action waits (no polling) */
} ep;
static u32 ep_fbuf[ES_FBUF_BYTES / 4];
static uint32_t ep_crc_tab[256];

uint32_t proto_crc32(const uint8_t *p, uint32_t n)   /* like proto.c (CRC-32, reflected 0xEDB88320) */
{
	uint32_t c = 0xffffffffu, i, k;

	if (!ep_crc_tab[1])
		for (i = 0; i < 256; i++) {
			c = i;
			for (k = 0; k < 8; k++)
				c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			ep_crc_tab[i] = c;
		}
	c = 0xffffffffu;
	while (n--)
		c = ep_crc_tab[(c ^ *p++) & 0xff] ^ (c >> 8);
	return ~c;
}

static void ep_c7(u32 where)
{
	if (mod_window_risk()) {
		ep.c7++;
		ep.c7_where = where;
	}
}

/* The ESP module lives on the same time as the loader: everything by which l0_tick moved ahead outside exchanges (menu ticks, test), the ESP module
 * goes through as well; the ESP module does not go backwards (the test sets an earlier time). */
static u32 ep_l0_last;

static void ep_sync(void)
{
	int32_t d = (int32_t)(l0_tick - ep_l0_last);

	if (d > 0)
		mod_advance((int64_t)d * 1000);       /* the millisecond fraction (ep.sub_us) is kept: the ms count runs by itself, like FW_TICK_MS */
	ep_l0_last = l0_tick;
}

static void ep_adv(u32 us)
{
	mod_advance(us);
	ep.sub_us += us;
	l0_tick += ep.sub_us / 1000u;
	ep.sub_us %= 1000u;
	ep_l0_last = l0_tick;
}

/* ---- port (like esp_host.c: 33 MHz, CS boundary 82 µs) ---- */
static u32 ep_xfer_us(u32 bytes) { return (bytes * 24u + 99u) / 100u; }
static void es_port_on(void) {}
static void es_port_off(void) {}
static int es_port_tx(const u32 *buf, u32 bytes)
{
	const u8 *b = (const u8 *)buf;

	ep_adv(82);
	ep_adv(ep_xfer_us(bytes));
	mod_tx(b, bytes);
	ep_adv(82);
	ep.tx_frames++;
	if (bytes >= 32 && buf[0] == 0x314c5344u && buf[2] == 10u && b[16] == 2 && !b[17] && !b[18] && !b[19])
		ep.apply_frames++;                     /* frame 10 op 2 "apply" went out onto the bus */
	if (bytes >= 32 && buf[0] == 0x314c5344u && buf[2] == 11u && b[16] == 5 && !b[17] && !b[18] && !b[19])
		ep.rst_frames++;
	return 0;
}
static int es_port_rx(u32 *buf, u32 bytes)
{
	ep_adv(ep_xfer_us(256));
	mod_tx(0, 0);                              /* idle */
	ep_adv(82);
	mod_miso((uint8_t *)buf, bytes);
	ep_adv(ep_xfer_us(bytes));
	mod_tx(0, 0);                              /* read */
	ep_adv(82);
	return 0;
}
static void es_port_delay_us(u32 us) { ep_adv(us); }
static u32 es_port_ms(void) { return l0_tick; }
static u32 es_port_seq(void) { return ++ep.seq; }
static u32 *es_port_fbuf(void) { return ep_fbuf; }

/* ---- environment (like ldr_esp_dev.c, on the model) ---- */
static u32 es_env_mode(void) { ep_c7(1); return ldr_mode; }
static int es_env_busy(void) { ep_c7(2); return (int)ldr_other_busy; }
static int es_env_question(void) { ep_c7(3); return upd_busy() || ldr_q_busy(); }
static u32 es_env_batt(void) { ep_c7(4); return ldr_batt_level(); }
static void es_env_wipe_secret(void) { ep_c7(5); ep.wipes++; }

/* ---- for tests ---- */
static void ep_reset_loader(void)              /* loader restarted: memory of ldr_esp.c — fresh (the ESP module — not) */
{
	memset(&es, 0, sizeof es);
	memset(&eq, 0, sizeof eq);
	memset(&rq, 0, sizeof rq);
	memset(&rqa, 0, sizeof rqa);
	memset(es_reply, 0, sizeof es_reply);
	memset(es_dsu, 0, sizeof es_dsu);
	memset(ep_fbuf, 0, sizeof ep_fbuf);
	memset(&eqa, 0, sizeof eqa);
	ep.seq = 0;
	ep_l0_last = l0_tick;                      /* S-7 and "apply" counters — across a loader restart (ep_counts_reset) */
}

void ep_counts_reset(void) { memset(&ep, 0, sizeof ep); }

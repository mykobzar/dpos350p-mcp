/* R4-a. The whole receiver: IQ → OFDM → FIC (ensemble) → selected DAB+ programme → AU (+ PAD: DLS, DL+, slide).
   Everything in one dab_rx_t structure (≈ 1.6 MB with the dab_cfg.h settings) — declare it static, no malloc needed.
   AAC is not decoded here: AUs and the ASC are passed out (faad2 is a separate task). */
#ifndef DAB_RX_H
#define DAB_RX_H
#include "dab_ofdm.h"
#include "dab_fic.h"
#include "dab_msc.h"
#include "dab_pad.h"

typedef struct {
	void *ctx;
	void (*on_au)(void *ctx, const uint8_t *au, int len);     /* AU with valid CRC, CRC stripped */
	void (*on_ens)(void *ctx, const dab_ens_t *e);             /* after every frame with valid FIBs */
	dab_pad_cb_t pad;                                          /* DLS / DL+ / slide (ctx is taken from here) */
} dab_rx_cb_t;

typedef struct {
	dab_ofdm_t ofdm;
	dab_fic_t fic;
	dab_ens_t ens;
	dab_msc_t msc;
	dab_pad_t pad;
	dab_rx_cb_t cb;
	int8_t fic_soft[DAB_FIC_BITS];
	uint32_t fic_frame;
	uint8_t fic_have;
	uint32_t want_sid;               /* 0 — no programme selected (FIC only) */
} dab_rx_t;

void dab_rx_init(dab_rx_t *rx, const dab_rx_cb_t *cb);   /* calls dab_tab_init/dab_rs_init */
size_t dab_rx_feed(dab_rx_t *rx, const int16_t *iq, size_t n);
int dab_rx_run(dab_rx_t *rx);        /* process everything in the ring; → number of symbol events */
/* select a programme: immediately if it is already in the ensemble, otherwise as soon as it appears in the FIC.
   → 1 configured, 0 waiting for FIC, -1 not DAB+ / not EEP / does not fit */
int dab_rx_select(dab_rx_t *rx, uint32_t sid);
/* subchannel given explicitly (from a saved scan) — MSC from the very first frame */
int dab_rx_select_subch(dab_rx_t *rx, int start, int size, int opt, int level);
#endif

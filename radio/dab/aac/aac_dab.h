/* R4-g. HE-AAC v2 (faad2 2.11.4, FIXED_POINT) for DAB+ on bare Cortex-A7: wrapper around NeAACDec*.
   Memory — only the static arena port/aac_arena.c (AAC_ARENA_SIZE); no stdio/files/time.
   Input — AUs from dab/c (on_au, without CRC) and ASC rx.msc.hdr.asc[0..asc_len). Output — int16, interleaved channels. */
#ifndef AAC_DAB_H
#define AAC_DAB_H
#include <stdint.h>
#include "port/aac_arena.h"

#ifndef AAC_STACK_SIZE
#define AAC_STACK_SIZE (128u * 1024u)   /* decoder's own stack (.bss), see aac_dab.c and README §3 */
#endif
#define AAC_STACK_CANARY 1024u          /* canary at the bottom of the own stack, checked after every decode */

/* own error codes (info->error / open return value); faad2 codes are 1…34 */
#define AAC_DAB_E_ARENA 200    /* arena exhausted inside faad2 → exit by jump, decoder unusable until aac_dab_open */
#define AAC_DAB_E_STACK 201    /* stack canary hit → decoder unusable until aac_dab_open */
#define AAC_DAB_E_DEAD 202     /* decode after E_ARENA/E_STACK without a new open */
#define AAC_DAB_E_CLOSED 203   /* decode without open */

typedef struct {
	uint32_t rate;       /* output rate (doubled with SBR), Hz */
	uint8_t channels;    /* output channels (mono + PS → 2) */
	uint8_t sbr, ps;     /* from the last frame: 0/1 (ps — whether PS was found) */
	uint8_t error;       /* faad2 error code of the last frame (0 — none); text — NeAACDecGetErrorMessage */
	uint32_t samples;    /* samples (all channels) in the last frame */
} aac_dab_info_t;

/* open the decoder on an ASC; 0 — ok, < 0 — invalid ASC/faad2, AAC_DAB_E_ARENA — arena too small (the arena is cleared).
   A repeated open closes the previous one itself and resets the arena — this is how the decoder recovers after an error. */
int aac_dab_open(const uint8_t *asc, int asc_len, aac_dab_info_t *info);
/* decode one AU; returns a pointer to PCM (faad2 internal buffer, valid until the next call)
   or 0 on error/delay (first AU), info is updated (info->error: faad2 1…34 or AAC_DAB_E_*) */
const int16_t *aac_dab_decode(const uint8_t *au, int len, aac_dab_info_t *info);
void aac_dab_close(void);
/* maximum depth of the decoder's own stack since the last open, bytes (0 on the PC) */
uint32_t aac_dab_stack_used(void);
/* 0 — usable; AAC_DAB_E_ARENA / E_STACK — aac_dab_open needed; AAC_DAB_E_CLOSED — not open */
int aac_dab_status(void);
/* canary test only: working part of the own stack (bytes from the top); takes effect from the next open */
void aac_dab_test_stack_limit(uint32_t bytes);
#endif

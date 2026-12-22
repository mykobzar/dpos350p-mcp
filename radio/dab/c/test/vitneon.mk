# R4-g: NEON Viterbi check on the PC (through neon_host.h) — separate from the R4-a Makefile (left untouched).
#   make -C test -f vitneon.mk run
# 1) t_vitneon: model vectors + random ones; 2) t_fic_vn, t_msc_vn — the same t_fic.c / t_msc.c, but dab_fic.c/dab_msc.c
#    built with -Ddab_viterbi=vit_both: every chain call (FIC and MSC, from model soft bits and from a recording) runs both versions and compares.
CC = gcc
CFLAGS = -O2 -g -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I..
B = ../build/host_vn
BASE = ../dab_math.c ../dab_fft.c ../dab_tab.c ../dab_vit.c ../dab_rs.c ../dab_ofdm.c ../dab_pad.c ../dab_rx.c ../dab_vit_neon.c
# 3) t_fic_neon, t_msc_neon — the same tests, the whole chain built with -DDAB_VIT_NEON=1 (as by default on A7): DAB_VITERBI = NEON.
all: $(B)/t_vitneon $(B)/t_fic_vn $(B)/t_msc_vn $(B)/t_fic_neon $(B)/t_msc_neon
$(B)/t_%_neon: t_%.c $(BASE) ../dab_fic.c ../dab_msc.c tutil.h ../*.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -DDAB_VIT_NEON=1 -o $@ $< $(BASE) ../dab_fic.c ../dab_msc.c -lm
$(B)/t_vitneon: t_vitneon.c ../dab_vit_neon.c ../dab_vit.c ../dab_tab.c ../*.h tutil.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -o $@ t_vitneon.c ../dab_vit_neon.c ../dab_vit.c ../dab_tab.c ../dab_math.c ../dab_fft.c -lm
$(B)/vn_%.o: ../dab_%.c ../*.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -Ddab_viterbi=vit_both -c -o $@ $<
$(B)/t_%_vn: t_%.c $(BASE) $(B)/vn_fic.o $(B)/vn_msc.o vit_both.c tutil.h ../*.h
	$(CC) $(CFLAGS) -o $@ $< $(BASE) $(B)/vn_fic.o $(B)/vn_msc.o vit_both.c -lm
run: all
	$(B)/t_vitneon
	$(B)/t_fic_vn
	$(B)/t_msc_vn
	$(B)/t_fic_neon
	$(B)/t_msc_neon

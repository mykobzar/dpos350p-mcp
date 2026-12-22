# R4-a: host tests (PC gcc). make -C test run
CC = gcc
S ?= /tmp/radio-scratch
CFLAGS = -O2 -g -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I.. -DREF='"$(S)/dabc"'
SRC = ../dab_math.c ../dab_fft.c ../dab_tab.c ../dab_vit.c ../dab_rs.c ../dab_ofdm.c ../dab_fic.c ../dab_msc.c ../dab_pad.c ../dab_rx.c
B = ../build/host
TESTS = t_fft t_sync t_ofdm t_fic t_msc t_pad
all: $(addprefix $(B)/,$(TESTS)) $(B)/dab_host
$(B)/%: %.c $(SRC) tutil.h ../*.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -o $@ $< $(SRC) -lm
$(B)/dab_host: ../dab_host.c $(SRC) ../*.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -o $@ ../dab_host.c $(SRC) -lm -ldl
# R4-r-2 (review R4r-6): model references are in $(S)/dabc; they are regenerated automatically when missing or when the model (dab/model/*.py) or
# dump_ref.py changes (stamp $(S)/dabc/.stamp). Manually: make -C dab/c/test S=dir ref
PY ?= python3
REFDEP = dump_ref.py $(wildcard ../../model/*.py)
$(S)/dabc/.stamp: $(REFDEP)
	@mkdir -p $(S)/dabc
	$(PY) -I dump_ref.py $(S)/dabc > $(S)/dabc/dump.log 2>&1 || { tail -5 $(S)/dabc/dump.log; exit 1; }
	@touch $@
ref:
	@rm -f $(S)/dabc/.stamp; $(MAKE) $(S)/dabc/.stamp
run: all $(S)/dabc/.stamp
	@for t in $(TESTS); do $(B)/$$t || exit 1; done
# R4-r-2 (review R4r-5): the mutant "integer offset search ±20 carriers" (as before V6) must make t_sync fail (offsets −40, +47, −63 kHz)
mut: $(S)/dabc/.stamp
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -DDAB_CFO_INT_MAX=20 -o $(B)/t_sync_mut20 t_sync.c $(SRC) -lm
	@if $(B)/t_sync_mut20 > $(S)/dabc/mut20.txt 2>&1; then echo "mutant ±20: NOT CAUGHT"; exit 1; else grep -m2 "FAIL" $(S)/dabc/mut20.txt | cut -c1-140; echo "mutant ±20: caught by t_sync"; fi

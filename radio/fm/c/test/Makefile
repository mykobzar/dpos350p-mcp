# R4-v: host tests (PC gcc). make -C test run
CC = gcc
S ?= /tmp/radio-scratch
CFLAGS = -O2 -g -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I.. -DSCR='"$(S)"'
SRC = ../fm_math.c ../fm_dsp.c ../fm_rds.c ../fm_front.c ../fm_meas.c ../fm_pll.c ../fm_rdsdem.c ../fm_audio.c ../fm_rx.c
B = ../build/host
TESTS = t_rds t_dsp t_rx
all: $(addprefix $(B)/,$(TESTS)) $(B)/fm_host
$(B)/%: %.c $(SRC) tutil.h ../*.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -o $@ $< $(SRC) -lm
$(B)/fm_host: ../fm_host.c $(SRC) ../*.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -DFM_PROF=1 -o $@ ../fm_host.c $(SRC) -lm
# R4-r-2 (review R4r-6): model reference data — in $(S)/fmc; regenerated automatically when missing or when the model (fm/model/*.py)
# or dump_ref.py changed (stamp $(S)/fmc/.stamp). Manually: make -C fm/c/test S=dir ref
PY ?= python3
REFDEP = dump_ref.py $(wildcard ../../model/*.py)
$(S)/fmc/.stamp: $(REFDEP)
	@mkdir -p $(S)/fmc
	$(PY) -I dump_ref.py $(S)/fmc -j 8 > $(S)/fmc/dump.log 2>&1 || { tail -5 $(S)/fmc/dump.log; exit 1; }
	@touch $@
ref:
	@rm -f $(S)/fmc/.stamp; $(MAKE) $(S)/fmc/.stamp
run: all $(S)/fmc/.stamp
	@for t in $(TESTS); do $(B)/$$t || exit 1; done
real: $(B)/fm_host
	$(B)/fm_host --check bob --wav $(S)/fm_c_101300.wav $(REC)/fm_101300.cs16
	$(B)/fm_host --check bob --R 3 $(REC)/fm_101300.cs16
	$(B)/fm_host --check bob --R 4 $(REC)/fm_101300.cs16
	$(B)/fm_host --check stereo --wav $(S)/fm_c_088200.wav $(REC)/fm_088200.cs16
	$(B)/fm_host --check stereo --R 3 $(REC)/fm_088200.cs16
	$(B)/fm_host $(REC)/fm_093100.cs16
REC ?= recordings

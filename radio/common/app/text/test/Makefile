# R4-z: host tests for RDS/DAB text and TII.  make -C common/app/text/test run
#   run   — tests on saved bytes (data/), no recordings needed
#   rec   — re-extract the bytes from Pluto recordings via fm/c and dab/c (their sources are only built)
#   tab   — regenerate ../text_tab.h and ../CHECK.md from the sources in ../dl
#   arm   — check that text.c/tii.c build with the app flags (mk.sh)
CC = gcc
CFLAGS = -O2 -g -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I..
B = ../build/host
REC ?= recordings
FMC = ../../../../fm/c
DABC = ../../../../dab/c
FMSRC = $(addprefix $(FMC)/,fm_math.c fm_dsp.c fm_rds.c fm_front.c fm_meas.c fm_pll.c fm_rdsdem.c fm_audio.c fm_rx.c)
DABSRC = $(addprefix $(DABC)/,dab_math.c dab_fft.c dab_tab.c dab_vit.c dab_rs.c dab_ofdm.c dab_fic.c dab_msc.c dab_pad.c dab_rx.c)
TC ?= $(HOME)/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-
ARMFLAGS = -marm -mcpu=cortex-a7 -mfloat-abi=soft -O2 -std=gnu11 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector -Wall -Wextra -Werror

all: $(B)/t_text $(B)/t_tii
OLD = $(DABC)/dab_tab.c $(DABC)/dab_fft.c $(DABC)/dab_math.c $(FMC)/fm_rds.c
$(B)/t_text: t_text.c ../text.c ../text.h ../text_tab.h ../../ui/font_m.h ../../ui/font_s.h $(OLD)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -I$(DABC) -I$(FMC) -o $@ t_text.c ../text.c $(OLD) -lm
$(B)/t_tii: t_tii.c ../tii.c ../tii.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -o $@ t_tii.c ../tii.c -lm
$(B)/rec_fm: rec_fm.c $(FMSRC)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -I$(FMC) -o $@ rec_fm.c $(FMSRC) -lm
$(B)/rec_dab: rec_dab.c $(DABSRC)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -I$(DABC) -o $@ rec_dab.c $(DABSRC) -lm
run: all
	$(B)/t_text
	$(B)/t_tii
rec: $(B)/rec_fm $(B)/rec_dab
	$(B)/rec_fm $(REC)/fm_101300.cs16 data/fm_101300.txt
	$(B)/rec_fm $(REC)/fm_093100.cs16 data/fm_093100.txt
	$(B)/rec_dab $(REC)/dab_7B_190640.cs16 data/dab_7B.txt data/dab_7B_null.f32
	sha256sum data/*
tab:
	python3 -I ../tools/mktab.py > /dev/null
arm:
	@mkdir -p ../build/arm
	$(TC)gcc $(ARMFLAGS) -I.. -c ../text.c -o ../build/arm/text.o
	$(TC)gcc $(ARMFLAGS) -I.. -c ../tii.c -o ../build/arm/tii.o
	$(TC)size ../build/arm/text.o ../build/arm/tii.o
	@$(TC)nm -u ../build/arm/text.o ../build/arm/tii.o
.PHONY: all run rec tab arm

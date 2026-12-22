#!/bin/sh
# DOOM build for the launcher — done right here, toolchain $HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi; run from patch/doom.
# doomgeneric (GPL-2, ozkl/doomgeneric, unmodified) — in $DG (default dpos350p/dl/doomgeneric_src/doomgeneric/doomgeneric
# of this repository copy; dl/ is outside git); our platform files are here. Output: doom.bin, doom.syms, doom.map; then:
#   python3 tools/mkplugin.py app patch/doom/doom.bin patch/doom/doom.syms patch/build/apps/DOOM.BIN --name DOOM --flags 1
set -e
TC=${TC:-$HOME/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-}
DG=${DG:-$(cd "$(dirname "$0")/../.." && pwd)/dpos350p/dl/doomgeneric_src/doomgeneric/doomgeneric}
ARCH="-marm -mcpu=cortex-a7 -mfloat-abi=soft"
COMMON="$ARCH -O2 -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 --specs=nano.specs"
SRC_DOOM="dummy am_map doomdef doomstat dstrings d_event d_items d_iwad d_loop d_main d_mode d_net f_finale f_wipe g_game hu_lib hu_stuff info i_cdmus i_endoom i_joystick i_scale i_sound i_system i_timer memio m_argv m_bbox m_cheat m_config m_controls m_fixed m_menu m_misc m_random p_ceilng p_doors p_enemy p_floor p_inter p_lights p_map p_maputl p_mobj p_plats p_pspr p_saveg p_setup p_sight p_spec p_switch p_telept p_tick p_user r_bsp r_data r_draw r_main r_plane r_segs r_sky r_things sha1 sounds statdump st_lib st_stuff s_sound tables v_video wi_stuff w_checksum w_file w_main w_wad z_zone w_file_stdc i_input i_video doomgeneric"
mkdir -p build
OBJS=""
for f in $SRC_DOOM; do
	[ build/$f.o -nt $DG/$f.c ] || ${TC}gcc $COMMON -w -c $DG/$f.c -o build/$f.o
	OBJS="$OBJS build/$f.o"
done
for f in dg_dpos syscalls; do
	${TC}gcc $COMMON -Wall -Wextra -Werror -Wno-unused-parameter -I$DG -c $f.c -o build/$f.o
	OBJS="$OBJS build/$f.o"
done
${TC}gcc $ARCH --specs=nano.specs -nostartfiles -T doom.ld -Wl,--gc-sections -Wl,--no-warn-rwx-segments -Wl,-Map,doom.map \
	-o doom.elf $OBJS -lc -lm -lgcc
${TC}objcopy -O binary --only-section=.text --only-section=.data doom.elf doom.bin
${TC}nm -n doom.elf > doom.syms
${TC}size -A doom.elf | grep -E "^\.(text|data|bss)"
grep -E " (plugin_init|__load_end|__bss_end|__heap_start)$" doom.syms

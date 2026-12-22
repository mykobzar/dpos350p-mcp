#!/bin/sh
# R4-r-2 (review R4r-5): mutants of the RT+ tag rules (fm_rds.c) — each must FAIL t_rds on its own case. PC only.
#   sh mut_rtp.sh <dir S with the fmc reference data (make S=… run creates them)>   → 0: all five caught
# Copies of fm_rds.c — in $S/mut_rtp/, the source is not changed. M1/M2 are anchored by indentation: the only two rtp_drop(d) lines (4 tabs — text changed without the A/B flag; 3 tabs — new text, old RT+ tags invalid).
set -e
H=$(cd "$(dirname "$0")" && pwd); S=$1; W=$S/mut_rtp; mkdir -p "$W"
SRC="fm_math.c fm_dsp.c fm_front.c fm_meas.c fm_pll.c fm_rdsdem.c fm_audio.c fm_rx.c"
rc=0
one() {   # name, sed, case, what
	cp "$H/../fm_rds.c" "$W/fm_rds_$1.c"
	sed -i "$2" "$W/fm_rds_$1.c"
	cmp -s "$H/../fm_rds.c" "$W/fm_rds_$1.c" && { echo "mutant $1 ($4): NOT APPLIED"; rc=1; return; }
	gcc -O2 -std=gnu11 -D_GNU_SOURCE -w -I"$H/.." -DSCR="\"$S\"" -o "$W/t_$1" "$H/t_rds.c" "$W/fm_rds_$1.c" $(for f in $SRC; do echo "$H/../$f"; done) -lm
	if "$W/t_$1" > "$W/out_$1.txt" 2>&1; then echo "mutant $1 ($4): NOT CAUGHT"; rc=1
	elif grep -q "$3:" "$W/out_$1.txt"; then echo "mutant $1 ($4): caught on $3"
	else echo "mutant $1 ($4): caught, but not on $3"; grep -m2 -E "FAIL|ERROR" "$W/out_$1.txt" | cut -c1-120; fi
}
one M1 's/^\t\t\t\trtp_drop(d);/\t\t\t\t;/' rtpnoab "character replacement does not clear the tags"
one M2 's/^\t\t\trtp_drop(d);/\t\t\t;/' rtpabst "A/B change does not clear the tags"
one M3 's/if (!d->rtp_have || !d->rt_ok || d->rt_pend)/if (!d->rtp_have || !d->rt_ok)/' rtppend "without the \"text is changing\" check"
one M4 's/if (d->rt_cand\[i\] >= 0)/if (0)/' rtpcand "without the candidate-character check"
one M5 's/if (s + n > d->rt_len + 1 || e <= s || (s > 0 \&\& rtp_alnum(d->rt\[s - 1\]) \&\& rtp_alnum(d->rt\[s\])) ||/if (s + n > d->rt_len + 1 || e <= s || 0 ||/; s/(e < d->rt_len \&\& rtp_alnum(d->rt\[e - 1\]) \&\& rtp_alnum(d->rt\[e\]))) {/0) {/' rtpchg "without the word-boundary check"
[ $rc = 0 ] && echo "RT+ mutants TOTAL: all caught" || echo "RT+ mutants TOTAL: SOME NOT CAUGHT"
exit $rc

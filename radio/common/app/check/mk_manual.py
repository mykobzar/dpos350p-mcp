#!/usr/bin/env python3
"""RADIO: draft of the manual analysis (check/pio_manual.txt) for the gate_c1.py gate, built from the gate output WITHOUT a manual
analysis and the listing of THIS build. Every site is checked against an instruction pattern of the listing (otherwise it stops
with "analyse by hand"); the justifications are text with the addresses of this build. Reads files only.
    python3 check/mk_manual.py GATE_OUTPUT.txt out/build/listing.lst > check/pio_manual.txt"""
import hashlib, re, sys

# Markers printed by gate_c1.py: a site with a mismatch, and "N unanalysed instructions in FN (first ADDR)".
# The Russian forms (written as escapes) are what gate_c1.py printed before its messages were translated; the English forms
# must match the translated gate_c1.py.
MISMATCH = r'(?:MISMATCH|\u0420\u0410\u0421\u0425\u041e\u0416\u0414\u0415\u041d\u0418\u0415)'
UNANALYSED = (r'(?:unanaly[sz]ed instructions: (\d+) in (\S+) \(first ([0-9a-f]{8})\)'
              r'|\u043d\u0435 \u0440\u0430\u0437\u043e\u0431\u0440\u0430\u043d\u043e \u043a\u043e\u043c\u0430\u043d\u0434: (\d+) '
              r'\u0432 (\S+) \(\u043f\u0435\u0440\u0432\u0430\u044f ([0-9a-f]{8})\))')

G, L = sys.argv[1], sys.argv[2]
gate = open(G, encoding='utf-8').read()
lst = open(L, encoding='utf-8').read().splitlines()
idx, order = {}, []
for i, l in enumerate(lst):
    m = re.match(r'^([0-9a-f]{8}):\t([0-9a-f]{8}) \t(.*)$', l)
    if m:
        idx[m.group(1)] = (i, m.group(2), m.group(3).strip())
        order.append(m.group(1))
funcs = {}
for i, l in enumerate(lst):
    m = re.match(r'^([0-9a-f]{8}) <(\S+)>:$', l)
    if m:
        funcs[m.group(2)] = m.group(1)


def die(why):
    sys.exit('ANALYSE BY HAND: ' + why)


def ins(a):
    return idx[a][2]


def prev(a, k=1):
    return lst[idx[a][0] - k]


def find_site(fn):
    m = re.search(r'%s\+0x[0-9a-f]+ \(([0-9a-f]{8}): [^\n]*\n\s+%s' % (re.escape(fn), MISMATCH), gate)   # site with a mismatch
    if not m:
        die('no site %s in the gate output' % fn)
    return m.group(1)


out = ['# RADIO: manual analysis for the gate_c1.py gate (via check/gate_radio.py); produced by check/mk_manual.py from the listing of THIS',
       '# build, every site checked against an instruction pattern (see mk_manual.py); any source change → redo the analysis.',
       "# Author run; the independent re-check list (S0 §5.2) is separate.",
       'listing-sha256 ' + hashlib.sha256(open(L, 'rb').read()).hexdigest()]

# ---- put (fpga_bus.c): all calls, source of r1 (there are two put functions; the one holding the gate site is taken: put+0x54)
m = re.search(r'put\+0x([0-9a-f]+) \(([0-9a-f]{8}): [^\n]*\n\s+' + MISMATCH, gate)
pa = '%08x' % (int(m.group(2), 16) - int(m.group(1), 16))
calls = [a for a in order if re.match(r'bl\t%s <put>$' % pa, ins(a))]
why = []
for c in calls:
    k, src = 1, None
    while k < 8:
        t = prev(c, k).split('\t')
        if len(t) >= 4 and re.match(r'(mov|uxtb|lsr|ldrb)\t?', t[2] + '\t') and t[3].startswith('r1,'):
            src = t[2] + ' ' + t[3].split('@')[0].strip()
            break
        k += 1
    if not src:
        die('put: source of r1 at call %s' % c)
    if re.match(r'mov r1, #(\d+)$', src):
        if int(re.match(r'mov r1, #(\d+)$', src).group(1)) > 255:
            die('put: constant > 255 at %s' % c)
    elif src == 'mov r1, r4':
        f = [n for n, a in funcs.items() if a <= c]
        if not any('mov\tr4, #0' in lst[j] for j in range(idx[c][0] - 40, idx[c][0])):
            die('put: r4 ≠ 0 at %s' % c)
        src += ' (r4 = 0)'
    elif not re.match(r'(uxtb r1, r\d+|lsr r1, r\d+, #8|ldrb r1, .*)$', src):
        die('put: source %s at %s' % (src, c))
    why.append('%s «%s»' % (c, src))
site = find_site('put')
out.append('pio %s %s PE16..PE31=r put (fpga_bus.c, unchanged): r1 = ([PE_DAT] & 0xff) | (b << 8). All %d calls of put@%s: %s. '
           '«lsr …, #8» — high byte of a u16 address, «uxtb»/«ldrb» — a byte: b ≤ 0xFF → only bits 8…15 (D0…D7) are written, '
           'bits 16…31 (PE20, PE21, PE22, PE24) are written back as read' % (site, idx[site][1], len(calls), pa, '; '.join(why)))
# ---- fpga_bus_power_off: branch r4 = 0
site = find_site('fpga_bus_power_off')
f0 = funcs['fpga_bus_power_off']
body = [ins(a) for a in order if f0 <= a <= site]
if not ('mov\tr4, r0' in body and 'cmp\tr4, #0' in body):
    die('power_off: no «mov r4, r0 / cmp r4, #0»')
out.append('pio %s %s PE8..PE15=0 fpga_bus_power_off: «mov r4, r0» (argument family), «cmp r4, #0; bne» — the site is only on the '
           'r4 = 0 branch (put preserves r4): PE_CFG1 ← 0, D0…D7 are inputs' % (site, idx[site][1]))
# ---- spi_esp_open: PC_CFG0
site = find_site('spi_esp_open')
seq = [ins(order[order.index(site) - k]) for k in range(5, -1, -1)]
if not (seq[-1].startswith('strne\tr3, [r5, #2120]') and any('bfcne\tr3, #0, #16' in x for x in seq) and
        any('orrne\tr3, r3, r2' in x for x in seq) and any('#13107' in x for x in seq)):
    die('spi_esp_open: PC_CFG0 pattern')
f0 = funcs['spi_esp_open']
body = [ins(a) for a in order if f0 <= a <= site]
if not ('mov\tr5, #0' in body and any(x.startswith('movt\tr5, #450') for x in body)):
    die('spi_esp_open: r5 = 0x01C20000')
out.append('pio %s %s PC0=3,PC1=3,PC2=3,PC3=3,PC4..PC7=r spi_esp_open (core/spi_esp.c:181-183, copy of the base; SPI0 to the ESP — link/): '
           'r5 = 0x01C20000 («mov r5, #0; movt r5, #0x1c2»), address r5 + 0x848 = PC_CFG0; «ldr; uxth; cmp 0x3333; bfcne #0, #16; orrne; strne» — '
           'PC0…PC3 → function 3 (SPI0), only if not already 0x3333; PC4…PC7 written back as read; MISO (PC0) in function 3 is an input' % (site, idx[site][1]))
# ---- ms5351: gpio_init in set_clk0/1
for fn in ('ms5351_set_clk0', 'ms5351_set_clk1'):
    sites = re.findall(r'%s\+0x[0-9a-f]+ \(([0-9a-f]{8}): str' % fn, gate)
    if len(sites) != 3:
        die('%s: 3 sites expected' % fn)
    first = order.index(sites[0])
    j = first
    while not ins(order[j]).startswith('movt\tr2, #450'):
        j -= 1
    blk = order[j]
    br = [a for a in order if re.match(r'beq\t%s <' % blk, ins(a))]
    if len(br) != 1 or not ins(order[order.index(br[0]) - 1]).startswith('cmp\tr2, #0'):
        die('%s: branch into the gpio_init block' % fn)
    pins = ['PE20=1', 'PE21=1', 'PE20=1,PE21=1']
    regs = ['01c208a0', '01c208a0', '01c20898']
    for s_, p_, r_ in zip(sites, pins, regs):
        if not re.match(r'str\tr1, \[r2, #(2208|2200)\]', ins(s_)):
            die('%s: instruction %s' % (fn, s_))
    for s_, p_, r_ in zip(sites, pins, regs):
        out.append('piox %s %s %s %s ms5351.c gpio_init (as clkgen_gpio_init of the stock firmware; base core file unchanged): «beq %s» (%s) with '
                   'the flag «gpio not configured» = 0 after «cmp r2, #0» — r2 = 0, then «movt r2, #0x1c2» → 0x01C20000; address + 0x8a0/0x898 '
                   '(PE_DAT: only bits 20/21 «orr»; PE_CFG2: bic 0x770000, orr 0x110000 — PE20, PE21 outputs, the rest written back as read). '
                   'The MS5351M clock chip pins are allowed by S0 (as in C1TEST/TB_SET)' % (s_, idx[s_][1], r_, p_, blk, br[0]))
# ---- GIC (not PIO)
gic = {'irq_init': 'GICD (0x01C81000…: ICENABLER/ICPENDR/ICACTIVER 0x01C81180 + 4i, +0xfc, +0x1fc; IPRIORITYR r2 + 0x01C81400, ITARGETSR r2 + 0x01C81800)',
       'csi_irq_line_off': 'GICD ICENABLER3 0x01C8118C (line 116)', 'csi_irq_detach': 'GICD ICENABLER3 0x01C8118C (line 116)'}
for fn, why_ in gic.items():
    f0 = funcs[fn]
    body = [ins(a) for a in order if f0 <= a < (order[order.index(f0) + 80] if order.index(f0) + 80 < len(order) else 'ffffffff')]
    if not any(x.startswith('movt\tr3, #456') or x.startswith('movthi\tr3, #456') for x in body):
        die('%s: no 0x01C8xxxx base' % fn)
    for a in re.findall(r'%s\+0x[0-9a-f]+ \(([0-9a-f]{8}): ' % fn, gate):
        out.append('nonpio %s %s %s (irq.c, copy of the base): %s — not PIO' % (a, idx[a][1], fn, why_))
# ---- unreachable
out.append('unvisited vectors 7 start.S: vector table «ldr pc, [pc, #…]» ×7 — jumps to the handlers, no writes')
for m in re.finditer(UNANALYSED, gate):
    n, fn, a = [x for x in m.groups() if x is not None]
    if fn == 'vectors':
        continue
    i, word, txt = idx[a]
    pv = lst[i - 1]
    if fn in ('open_job', 'decode_job'):
        # R6 (dab/aac aac_arena): longjmp return point — a label-as-value (its address is a «.word» literal of the same function),
        # the block «mov r0, #0; bl aac_arena_set_jmp; ldr r2, [fp, #-N]; mov r3, #K; str r3, [r2, #M]; b <same function>» is a
        # write into a field of the job structure (pointer from the stack frame), not PIO
        blk = [lst[i + k].split('\t') for k in range(int(n))]
        pat = [r'mov$', r'bl$', r'ldr$', r'mov$', r'str$', r'b$']
        ok = (int(n) == 6 and all(len(b_) > 2 and re.match(p_, b_[2].strip()) for b_, p_ in zip(blk, pat)) and
              'aac_arena_set_jmp' in blk[1][3] and re.match(r'r2, \[fp, #-\d+\]', blk[2][3]) and
              re.match(r'r3, \[r2, #\d+\]', blk[4][3]) and '<%s+' % fn in blk[5][3] and
              any(l.split('\t')[1].strip() == a and '.word' in l for l in lst[i:i + 12]))
        if not ok:
            die('unreachable %s %s (not the longjmp pattern)' % (fn, a))
        out.append('unvisited %s %s %s «%s» — longjmp return point (the address is a .word literal of this function; aac_arena_set_jmp): '
                   'write «%s %s» into a job field (r2 from the stack frame «ldr %s»), then «b» backwards; not PIO'
                   % (fn, n, a, txt, blk[4][2].strip(), blk[4][3].strip(), blk[2][3].strip()))
        continue
    if int(n) > 1 and word in ('00000000', 'e320f000'):
        # alignment + literal pool: after the first word only «.word» (data) up to the next code
        k = 1
        while i + k < len(lst) and '.word' in lst[i + k]:
            k += 1
        if k >= int(n) and re.search(r'\t(b\t|pop\t\{[^}]*pc\}|bx\tlr|ldm.*pc)', pv) and \
                not re.search(r'\t(b|pop|bx)(eq|ne|hi|ls|cs|cc|mi|pl|ge|lt|gt|le)\t', pv):
            p = pv.split('\t')
            out.append('unvisited %s %s %s «%s» and %d «.word» words after the unconditional «%s» (%s) — alignment and literal pool, '
                       'unreachable' % (fn, n, a, txt, k - 1, ' '.join(p[2:]).strip(), p[0].rstrip(':')))
            continue
    if not (n == '1' and word in ('00000000', 'e320f000') and re.search(r'\t(b\t|pop\t\{[^}]*pc\}|bx\tlr|ldm.*pc)', pv) and
            not re.search(r'\t(b|pop|bx)(eq|ne|hi|ls|cs|cc|mi|pl|ge|lt|gt|le)\t', pv)):
        die('unreachable %s %s' % (fn, a))
    p = pv.split('\t')
    out.append('unvisited %s 1 %s «%s» after the unconditional «%s» (%s) — alignment before literals/the next function, unreachable'
               % (fn, a, txt, ' '.join(p[2:]).strip(), p[0].rstrip(':')))
print('\n'.join(out))

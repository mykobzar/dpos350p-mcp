#!/usr/bin/env python3
"""M0-S (S-1): insertions into a copy of the source — each one must make the check_lines.py gate refuse. Compiled with the command from
compile_commands.json (the same compiler and flags), the object of the copy + the upd_logic/cfg_logic objects of the build."""
import json, os, re, shutil, subprocess, sys, tempfile, glob
ESP = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
ANCHOR = '    pins_safe();'   # code only, without the line comment: comments may change, the code does not
INS = [
 ('direct address DR_REG_GPIO_BASE+0x38', 'main.c', ANCHOR, ANCHOR + '\n    REG_WRITE(DR_REG_GPIO_BASE + 0x38, BIT(PIN_CS));'),
 ('((volatile uint32_t*)&IO_MUX)[n] |= BIT(8)', 'main.c', ANCHOR, ANCHOR + '\n    ((volatile uint32_t *)&IO_MUX)[PIN_CS] |= BIT(8);'),
 ('inline-asm sw', 'main.c', ANCHOR, ANCHOR + '\n    { uint32_t a = 0x38, v = BIT(12); a += 0x6009100; a += 0x59000000 - 0x8d00 + 0x8d00 - 0x0; __asm__ volatile("sw %0, 0(%1)" :: "r"(v), "r"(a)); }'),
 ('address 0x60091000u|0x38u', 'main.c', ANCHOR, ANCHOR + '\n    *(uint32_t *)(0x60091000u | 0x38u) = BIT(12);'),
 ('macro', 'main.c', ANCHOR, '#define SNEAKY_PULL(p) gpio_set_pull_mode((p), GPIO_PULLUP_ONLY)\n' + ANCHOR + '\n    SNEAKY_PULL(PIN_CS);'),
 ('function pointer', 'main.c', ANCHOR, ANCHOR + '\n    { esp_err_t (*volatile f)(gpio_num_t, uint32_t) = gpio_set_level; f(PIN_CS, 1); }'),
 ('second call in the function (sl_window_close)', 'spilink.c', '    gpio_set_direction(PIN_MISO, GPIO_MODE_INPUT);\n    s_sl_window = false;\n',
  '    gpio_set_direction(PIN_MISO, GPIO_MODE_INPUT);\n    gpio_set_direction(PIN_MISO, GPIO_MODE_INPUT_OUTPUT);\n    s_sl_window = false;\n'),
 ('gpio_ll_* (gpio_ll_pullup_en on CS)', 'main.c', ANCHOR, ANCHOR + '\n    gpio_ll_pullup_en(&GPIO, PIN_CS);'),
 ('new IDF function without a pin name (only the external symbol list)', 'main.c', ANCHOR, ANCHOR + '\n    esp_wifi_set_max_tx_power(80);'),
 ('new pin function gpio_hold_en', 'main.c', ANCHOR, ANCHOR + '\n    gpio_hold_en(PIN_CS);'),
 ('integer computed at run time → pointer, __atomic_store_n', 'main.c', ANCHOR,
  ANCHOR + '\n    { volatile uint32_t hi = 0x6009; uint32_t a = (hi << 16) | 0x1038; __atomic_store_n((uint32_t *)a, BIT(12), __ATOMIC_SEQ_CST); }'),
 ('typeof(GPIO)', 'main.c', ANCHOR, ANCHOR + '\n    { extern __typeof__(GPIO) GPIO; }'),
]
cc = [e for e in json.load(open(ESP + '/build_c5/compile_commands.json')) if e['file'].endswith('/main/main.c')][0]
other = [o for o in glob.glob(ESP + '/build_c5/esp-idf/main/CMakeFiles/__idf_main.dir/*.obj') if not o.endswith('main.c.obj')]
caught = 0
for name, f, a, b in INS:
    d = tempfile.mkdtemp()
    for x in os.listdir(ESP + '/main'):
        shutil.copy(os.path.join(ESP, 'main', x), d)
    p = os.path.join(d, f); s = open(p).read()
    assert a in s, name
    open(p, 'w').write(s.replace(a, b, 1))
    obj = os.path.join(d, 'main.c.obj')
    cmd = cc['command'].replace(cc['file'], os.path.join(d, 'main.c'))
    cmd = re.sub(r'-o \S+', '-o ' + obj, cmd)
    cmd = cmd.replace('-I' + ESP + '/main', '-I' + d)
    r = subprocess.run(cmd, shell=True, cwd=cc['directory'], capture_output=True, text=True)
    if r.returncode:
        print('%-60s DID NOT BUILD: %s' % (name, r.stderr[-400:])); continue
    r = subprocess.run([sys.executable, ESP + '/check/check_lines.py', '--main', d, '--obj', obj] + other + ['--no-elf'],
                       capture_output=True, text=True)
    why = [l.strip('  -') for l in r.stdout.splitlines() if l.startswith('  -')]
    ok = r.returncode == 1 and why
    caught += bool(ok)
    print('%-60s %s' % (name, 'REFUSED (code %d)' % r.returncode if ok else 'MISSED!'))
    for w in why: print('      ' + w)
    shutil.rmtree(d)
print('refused on %d of %d insertions' % (caught, len(INS)))

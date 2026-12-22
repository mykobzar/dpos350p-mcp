#!/usr/bin/env python3
"""M0-A: "pins" gate for the ESP module firmware (per the general spec §5.3, the ESP module spec §5.6 item 2, rule 7a.9). Revision 2 (return 1, S-2).

Two checks, both compared with the list check/LINES.md; any mismatch — refusal (code 1).

1. OBJECT CODE (the main check): the objects of the main component (build_c5/esp-idf/main/CMakeFiles/__idf_main.dir/*.obj — all of the
   firmware code in one translation unit main.c) are disassembled with riscv32-esp-elf-objdump -dr. For each function the set of
   references to "pin" symbols is collected: relocations to gpio_*, rtc_gpio_*, rtcio_*, esp_rom_gpio_*, the register symbols GPIO, IO_MUX,
   LP_IO_MUX, LP_AON, LP_GPIO, PMU, drivers with pins (spi_slave_*, spi_bus_*, ledc_*, uart_set_pin…), sleep, restart,
   crash handlers (__real_*), and also to our own functions that drive the lines (WRAPPERS); plus register addresses built by the lui
   instruction (0x60090 IO_MUX, 0x60091 GPIO, 0x600b0 PMU, 0x600b1 LP_AON, 0x600b4 LP_IO_MUX/LP_GPIO) — a direct write by address.
   Relocations in data sections (a function pointer in an initializer) — entry "(data: section)". Table
   <!-- obj:begin --> … <!-- obj:end -->: function, symbol. Inline functions disappear in the object — their references are seen
   in the caller; so the object table is its own, not the same as the source table. A reference to a register is both a read and a write (the object
   does not distinguish them); this is marked in the list.
2. SOURCE: in main/*.c, *.h all mentions of the same names (call, pointer, #define body, initializer), the GPIO/IO_MUX/LP_* register
   macros (`*_REG`, except reads via REG_READ), numeric addresses 0x6009xxxx/0x600Bxxxx, writes through a pointer to
   gpio_dev_t (`->enable…`, `->out…`, `->func_out_sel_cfg`, `->pin`). Table <!-- lines:begin --> … <!-- lines:end -->:
   file, function (or `#define NAME`, `(outside a function)`), what, count.
Plus the ESP-IDF version — the one the list was made for.

M0-S (repeat of the M0-A review, S-1, M-4) — three more checks, also refusing:
3. BANS IN THE SOURCE: any occurrence of `DR_REG_*_BASE`, `asm`/`__asm__`, `&GPIO`/`&IO_MUX`/`&LP_*`, casts to
   `volatile <type> *`, numeric peripheral addresses 0x60xxxxxx (incl. with a u/l suffix) — refusal, except the places in the table
   <!-- forbid:begin --> … <!-- forbid:end --> (file, function, pattern, count, reason). A new place or a different count — refusal.
4. EXTERNAL SYMBOLS: a frozen list of all external undefined symbols of the main component objects (`nm -u` over all
   *.obj) — table <!-- nmu:begin --> … <!-- nmu:end -->. A new external symbol (a new IDF/ROM function, register, driver) —
   refusal until the list is revised; a vanished one — too (the list is kept exact).
5. ELF (build_c5/dposesp.elf): `mspi_init` calls `__wrap_esp_mspi_pin_init` as its first call (removal of the chip reset pulls,
   B-1), the wrapper removes the pulls before calling `__real_esp_mspi_pin_init`; the first entry of the startup function array
   (`_esp_system_init_fn_array_start`) — `ln_early_init`.

Usage: check/check_lines.py [--main DIR] [--obj FILE.obj …] [--idf DIR] [--dump] [--dump-obj]
  without --obj the build_c5 build next to main is used (no build — refusal: run ./build.sh c5 first).
Python standard library only.
"""
import argparse
import glob
import os
import re
import subprocess
import sys
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.normpath(os.path.join(HERE, '..', 'main'))
OBJDIR = os.path.normpath(os.path.join(HERE, '..', 'build_c5', 'esp-idf', 'main', 'CMakeFiles', '__idf_main.dir'))
LIST = os.path.join(HERE, 'LINES.md')

# Our own firmware functions that change the lines to the device (directly or through the functions they call).
WRAPPERS = ['pins_safe', 'pins_release_now', 'pins_release_shutdown', 'panic_entry_release', 'btn_press', 'btn_release',
            'fs_press_if_on', 'fs_task', 'fs_cmd', 'fs_frame', 'jtag_lines_take', 'jtag_lines_free', 'jtag_tick', 'jtag_clock',
            'jtag_read_dr', 'jtag_read_op', 'fl_ir', 'fl_dr32', 'fl_shift', 'fl_status', 'fl_poll', 'fl_cfg_on', 'fl_cfg_off',
            'fl_read32', 'fl_load', 'fl_restore_stock', 'sl_window_open', 'sl_window_close', 'sl_timer_cb', 'sl_lines_quiet',
            'sl_drv_free', 'sl_start', 'sl_start_locked', 'sl_stop', 'sl_frame', 'sleep_now', 'restart_later',
            'ln_tms_pull_apply', 'ln_tms_pull_rule', 'ln_watch_start', 'ln_watch_cb', 'ln_active_uncmd', 'ln_reset_isr',
            'ln_early_pulls_off', 'fan_set', 'fs_watch_cb', 'sl_task', 'monitor_task',
            'upd_restart_task',   # M0.2: restart task on frame 10 op 5 (→ restart_later → esp_restart)
            # M1-A (ESP module spec §5.3, §5.4): hold key — press, timer for a press of N ms, RESET watcher, "release" command,
            # rule 5.3 (reading pin 6 over JTAG and releasing)
            'btn_press_hold', 'btn_timer_cb', 'btn_off_cb', 'btn_cmd_release', 'key_rule_check', 'key_id_ok']
PIN_NAMES = r'''
      gpio_(?!get_level\b|ll_get_level\b|ll_get_io_config\b|num_t\b|config_t\b|io_config_t\b|mode_t\b|isr_t\b|dev_t\b
             |int_type_t\b|pull_mode_t\b|pullup_t\b|pulldown_t\b|num\b)\w+
    | rtc_gpio_(?!is_valid_gpio\b|get_level\b)\w+
    | rtcio_\w+
    | esp_rom_gpio_\w+
    | REG_WRITE | REG_SET_BIT | REG_CLR_BIT | REG_SET_FIELD | REG_SET_BITS | WRITE_PERI_REG | SET_PERI_REG_MASK
    | CLEAR_PERI_REG_MASK | SET_PERI_REG_BITS | PIN_FUNC_SELECT | PIN_INPUT_ENABLE | PIN_INPUT_DISABLE
    | PIN_PULLUP_EN | PIN_PULLUP_DIS | PIN_PULLDWN_EN | PIN_PULLDWN_DIS
    | ledc_(?!timer_config_t\b|channel_config_t\b)\w+
    | spi_slave_(?!transaction_t\b|interface_config_t\b)\w+ | spi_bus_(?!config_t\b)\w+ | spicommon_\w+
    | uart_set_pin | uart_driver_install | i2c_\w+ | rmt_\w+ | mcpwm_\w+ | sdm_\w+ | dedic_gpio_\w+
    | esp_sleep_\w+ | esp_deep_sleep_\w+ | esp_light_sleep_\w+
    | esp_restart | esp_ota_mark_app_invalid_rollback_and_reboot | esp_register_shutdown_handler
    | __real_\w+ | __wrap_\w+
'''
NAME_RE = re.compile(r'\b(' + PIN_NAMES + '|' + '|'.join(WRAPPERS) + r')\b', re.X)
STRUCT_RE = re.compile(r'\b(GPIO|IO_MUX|LP_AON|LP_IO_MUX|LP_GPIO|RTCIO|PMU)\s*\.\s*([\w\[\].]+)\s*(\|=|&=|=(?!=))')
REGMAC_RE = re.compile(r'\b((?:GPIO|IO_MUX|LP_AON|LP_IO_MUX|LP_GPIO|RTC_IO|PMU|PERIPHS_IO_MUX)\w*_REG)\b')
ADDR_RE = re.compile(r'\b0x600(?:9[01]|[bB][014])[0-9a-fA-F]{3}[uUlL]*\b')   # M0-S: also with a suffix (0x60091000u)
PTRW_RE = re.compile(r'->\s*((?:enable|out|func_out_sel_cfg|pin|status|gpio)\w*)')
DEVPTR_RE = re.compile(r'\b(gpio_dev_t|io_mux_dev_t|lp_io_mux_dev_t|lp_aon_dev_t)\s*\*')
OBJ_SYM_RE = re.compile(r'^(' + PIN_NAMES + r'|GPIO|IO_MUX|LP_AON|LP_IO_MUX|LP_GPIO|PMU|GPIO_\w+|IO_MUX_\w+|' +
                        '|'.join(WRAPPERS) + r')$', re.X)
LUI_RE = re.compile(r'\blui\s+\w+,\s*0x(60090|60091|600b0|600b1|600b4)\b')


def strip_c(src):
    """Comments and strings — spaces of the same length (line numbers are kept)."""
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if src.startswith('//', i):
            j = src.find('\n', i)
            j = n if j < 0 else j
            out.append(' ' * (j - i)); i = j
        elif src.startswith('/*', i):
            j = src.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r'[^\n]', ' ', src[i:j])); i = j
        elif c in '"\'':
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if src[j] == '\\' else 1
            j += 1
            out.append(c + ' ' * (j - i - 2) + c); i = j
        else:
            out.append(c); i += 1
    return ''.join(out)


def functions(code):
    """[(name, start, end)] of top-level functions by braces (#define lines are skipped)."""
    res, depth, start, name = [], 0, None, None
    lines_def = set()
    pos = 0
    for ln in code.splitlines(True):
        if ln.lstrip().startswith('#'):
            lines_def.update(range(pos, pos + len(ln)))
        pos += len(ln)
    for m in re.finditer(r'[{}]', code):
        if m.start() in lines_def:
            continue
        if m.group() == '{':
            if depth == 0:
                head = code[max(0, m.start() - 400):m.end()]
                head = head[head.rfind(';') + 1:] if ';' in head else head
                head = head[head.rfind('}') + 1:] if '}' in head else head
                fm = re.search(r'([A-Za-z_]\w*)\s*\((?:[^()]|\([^()]*\))*\)\s*(?:IRAM_ATTR\s*)?\{$', head.strip())
                name = fm.group(1) if fm else None
                start = m.start()
            depth += 1
        else:
            depth -= 1
            if depth == 0:
                res.append((name or '(outside a function)', start, m.end()))
    return res


def scan_source(main_dir):
    found = Counter()
    for fn in sorted(os.listdir(main_dir)):
        if not fn.endswith(('.c', '.h')) or fn == 'secrets.h':
            continue
        code = strip_c(open(os.path.join(main_dir, fn), encoding='utf-8').read())
        funcs = functions(code)
        lines = code.splitlines()

        def owner(pos):
            for name, a, b in funcs:
                if a <= pos < b:
                    return name
            ln = lines[code.count('\n', 0, pos)]
            m = re.match(r'\s*#\s*define\s+(\w+)', ln)
            return '#define ' + m.group(1) if m else '(outside a function)'

        def add(pos, what, end):
            who = owner(pos)
            ln_txt = lines[code.count('\n', 0, pos)]
            if who == '(outside a function)':
                # a definition or prototype of our own function / wrapper — not a mention
                if re.match(r'\s*(?:static\s+)?(?:inline\s+)?(?:void|bool|int|esp_err_t|uint32_t|const\s+char\s*\*)\s*'
                            r'(?:IRAM_ATTR\s+)?\**\s*' + re.escape(what) + r'\s*\(', ln_txt):
                    return
            nxt = code[end:end + 40].lstrip()
            kind = what if nxt.startswith('(') else what + ' (name without a call)'
            if re.search(r'\.callback\s*=\s*$', code[max(0, pos - 30):pos]):
                kind = what + ' (timer handler)'
            elif re.search(r'\bxTaskCreate\w*\s*\(\s*$', code[max(0, pos - 30):pos]):
                kind = what + ' (task)'
            found[(fn, who, kind)] += 1

        for m in NAME_RE.finditer(code):
            add(m.start(1), m.group(1), m.end(1))
        for m in STRUCT_RE.finditer(code):
            found[(fn, owner(m.start(1)), m.group(1) + '.' + m.group(2) + ' (write)')] += 1
        for m in REGMAC_RE.finditer(code):
            before = code[max(0, m.start() - 12):m.start()]
            if re.search(r'REG_READ\s*\(\s*$', before):
                continue
            found[(fn, owner(m.start()), m.group(1) + ' (register address)')] += 1
        for m in ADDR_RE.finditer(code):
            found[(fn, owner(m.start()), m.group(0) + ' (address)')] += 1
        for m in PTRW_RE.finditer(code):
            found[(fn, owner(m.start()), '->' + m.group(1) + ' (field via pointer)')] += 1
        for m in DEVPTR_RE.finditer(code):
            found[(fn, owner(m.start()), m.group(1) + ' * (pointer to registers)')] += 1
    return found


# M0-S (S-1, a): forbidden patterns — only in the places of the forbid table
FORBID = [
    ('DR_REG_*_BASE', re.compile(r'\bDR_REG_\w+_BASE\b')),
    ('asm', re.compile(r'\b(?:asm|__asm__|__asm)\b')),
    ('&GPIO/&IO_MUX/&LP_*', re.compile(r'&\s*\(?\s*(?:GPIO|IO_MUX|LP_\w+|RTCIO|PMU)\b')),
    ('(volatile … *)', re.compile(r'\(\s*(?:const\s+)?volatile\s+[A-Za-z_]\w*(?:\s+[A-Za-z_]\w*)*\s*\*\s*\)|'
                                 r'\(\s*[A-Za-z_]\w*\s+volatile\s*\*\s*\)')),
    ('address 0x60xxxxxx', re.compile(r'\b0x60[0-9a-fA-F]{6}[uUlL]*\b')),
    # M0-S (review of the combined M0, pins S-2): ANY cast to a pointer — an integer (incl. one computed at run time,
    # __atomic_store_n to such an address) cannot be told apart from a pointer by a regular expression, so only places
    # from the table with a reason are allowed. An implicit integer → pointer without a cast is a compile error (GCC 14: -Wint-conversion is an error).
    ('(T *) cast to a pointer', re.compile(r'\(\s*(?:(?:const|volatile|struct|union|enum|unsigned|signed)\s+)*[A-Za-z_]\w*'
                                               r'(?:\s+(?:const|volatile))*\s*\*+\s*(?:const\s*|volatile\s*)*\)')),
    ('typeof(GPIO|IO_MUX|LP_*)', re.compile(r'\b(?:typeof|__typeof__|__typeof)\s*\(\s*\(?\s*(?:GPIO|IO_MUX|LP_\w+|RTCIO|PMU)\b')),
]


def scan_forbidden(main_dir):
    found = Counter()
    for fn in sorted(os.listdir(main_dir)):
        if not fn.endswith(('.c', '.h')) or fn == 'secrets.h':
            continue
        code = strip_c(open(os.path.join(main_dir, fn), encoding='utf-8').read())
        funcs = functions(code)
        lines = code.splitlines()
        for what, rx in FORBID:
            for m in rx.finditer(code):
                who = next((n for n, a, b in funcs if a <= m.start() < b), None)
                if who is None:
                    ln = lines[code.count('\n', 0, m.start())]
                    dm = re.match(r'\s*#\s*define\s+(\w+)', ln)
                    who = '#define ' + dm.group(1) if dm else '(outside a function)'
                found[(fn, who, what)] += 1
    return found


def tool(name):
    c = sorted(glob.glob(os.path.expanduser('~/.espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-' + name)))
    return c[-1] if c else 'riscv32-esp-elf-' + name


def scan_nmu(objs):
    """M0-S (S-1, c): all external undefined symbols of the main component objects."""
    syms, defined = set(), set()
    for o in objs:
        out = subprocess.run([tool('nm'), '-u', o], capture_output=True, text=True, check=True).stdout
        for ln in out.splitlines():
            parts = ln.split()
            if parts:
                syms.add(parts[-1])
        out = subprocess.run([tool('nm'), '--defined-only', o], capture_output=True, text=True, check=True).stdout
        defined.update(ln.split()[-1] for ln in out.splitlines() if ln.split())
    return syms - defined   # references between objects of the component itself (upd_port_* ↔ upd_logic) — not external


WRAP_FROZEN = ['esp_mspi_pin_init', 'esp_panic_handler', 'panicHandler', 'xt_unhandled_exception']   # M0-S: see LINES.md §3e


def wrap_list(cmake):
    """Symbols -Wl,--wrap=… in main/CMakeLists.txt (without comment lines)."""
    txt = ''.join(l for l in open(cmake, encoding='utf-8') if not l.lstrip().startswith('#'))
    return sorted(set(re.findall(r'-Wl,--wrap=(\w+)', txt)))


def check_wraps(elf, cmake, want):
    """M0-S (review of the combined M0, pins S-1): the --wrap list matches the frozen one; in the ELF every symbol has __wrap_, and all
    references to the real symbol (calls, jumps, address loads) — only from the wrapper itself (and inside the symbol itself)."""
    bad = []
    have = wrap_list(cmake) if os.path.exists(cmake) else []
    for x in sorted(set(want) - set(have)):
        bad.append('WRAP: main/CMakeLists.txt has no -Wl,--wrap=%s (frozen list LINES.md §3e)' % x)
    for x in sorted(set(have) - set(want)):
        bad.append('WRAP: new -Wl,--wrap=%s — not in the frozen list (revision)' % x)
    if not os.path.exists(elf):
        return bad + ['ELF: missing ' + elf]
    out = subprocess.run([tool('objdump'), '-d', '--no-show-raw-insn', elf], capture_output=True, text=True, check=True).stdout
    syms = {l.split()[2] for l in subprocess.run([tool('nm'), elf], capture_output=True, text=True, check=True).stdout.splitlines()
            if len(l.split()) == 3}
    refs = {x: [] for x in want}
    fn = None
    tok = re.compile(r'<([A-Za-z_]\w*)(?:\+0x[0-9a-f]+)?>')
    for ln in out.splitlines():
        m = re.match(r'^[0-9a-f]+ <([^>]+)>:$', ln)
        if m:
            fn = m.group(1)
            continue
        for t in tok.findall(ln):
            if t in refs and fn not in (t, '__wrap_' + t):
                refs[t].append('%s: %s' % (fn, ln.strip()))
    for x in want:
        if '__wrap_' + x not in syms:
            bad.append('ELF: no __wrap_%s — the wrapper is not linked' % x)
        for r in refs[x][:5]:
            bad.append('ELF: reference to %s bypassing __wrap_%s — %s' % (x, x, r))
        if len(refs[x]) > 5:
            bad.append('ELF: … %d more references to %s bypassing the wrapper' % (len(refs[x]) - 5, x))
    return bad


def check_elf(elf):
    """M0-S (M-4): order of the early pull removal in the built image. → list of mismatches."""
    bad = []
    if not os.path.exists(elf):
        return ['ELF: missing ' + elf + ' (run ./build.sh c5 first)']
    nm = {}
    for ln in subprocess.run([tool('nm'), elf], capture_output=True, text=True, check=True).stdout.splitlines():
        p = ln.split()
        if len(p) == 3:
            nm.setdefault(p[2], int(p[0], 16))

    def dis(fn):
        out = subprocess.run([tool('objdump'), '-d', '--no-show-raw-insn', '--disassemble=' + fn, elf],
                             capture_output=True, text=True, check=True).stdout
        a = out.find('<%s>:' % fn)
        return out[a:].splitlines()[1:] if a >= 0 else []

    calls = [l for l in dis('mspi_init') if re.search(r'\b(jalr?|call|tail|j)\b.*<', l)]
    first = re.search(r'<([^>+]+)', calls[0]).group(1) if calls else None
    if first != '__wrap_esp_mspi_pin_init':
        bad.append('ELF: the first call in mspi_init is %s, not __wrap_esp_mspi_pin_init (B-1: chip reset pulls)' % first)
    w = dis('__wrap_esp_mspi_pin_init')
    ci = next((i for i, l in enumerate(w) if 'esp_mspi_pin_init' in l and re.search(r'\b(jalr?|call|tail|j)\b', l)), None)
    if ci is None:
        bad.append('ELF: __wrap_esp_mspi_pin_init does not call esp_mspi_pin_init')
    else:
        stores = [l for l in w[:ci] if re.search(r'\bs[wbh]\b', l)]
        if len(stores) < 2:
            bad.append('ELF: __wrap_esp_mspi_pin_init: %d register writes before calling esp_mspi_pin_init (need ≥ 2: TMS, CS)' % len(stores))
    st = nm.get('_esp_system_init_fn_array_start')
    fnp = nm.get('__esp_system_init_fn_ln_early_init')
    if st is None or fnp is None:
        bad.append('ELF: no _esp_system_init_fn_array_start or __esp_system_init_fn_ln_early_init')
    else:
        out = subprocess.run([tool('objdump'), '-s', '--start-address=0x%x' % st, '--stop-address=0x%x' % (st + 4), elf],
                             capture_output=True, text=True, check=True).stdout
        m = re.search(r'^\s*%x\s+([0-9a-f]{8})' % st, out, re.M)
        v = int.from_bytes(bytes.fromhex(m.group(1)), 'little') if m else None
        if v != fnp:
            who = next((k for k, a in nm.items() if a == v), hex(v) if v is not None else '?')
            bad.append('ELF: the first IDF startup function is %s, not ln_early_init' % who)
    return bad


def objdump_tool():
    c = sorted(glob.glob(os.path.expanduser('~/.espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-objdump')))
    return c[-1] if c else 'riscv32-esp-elf-objdump'


def scan_obj(objs):
    tool = objdump_tool()
    found = set()
    for o in objs:
        out = subprocess.run([tool, '-dr', '--no-show-raw-insn', o], capture_output=True, text=True, check=True).stdout
        fn = None
        for ln in out.splitlines():
            m = re.match(r'^[0-9a-f]+ <([^>]+)>:$', ln)
            if m:
                if not m.group(1).startswith('.'):   # local labels (.L…, .LBB…) — inside the current function
                    fn = m.group(1)
                continue
            m = re.search(r'\bR_RISCV_\w+\s+([^\s+]+)', ln)
            if m and fn and OBJ_SYM_RE.match(m.group(1)) and m.group(1) != fn:
                found.add((fn, m.group(1)))
            m = LUI_RE.search(ln)
            if m and fn:
                found.add((fn, 'address 0x' + m.group(1) + 'xxx'))
        out = subprocess.run([tool, '-r', o], capture_output=True, text=True, check=True).stdout
        sec = None
        for ln in out.splitlines():
            m = re.match(r'^RELOCATION RECORDS FOR \[([^\]]+)\]:', ln)
            if m:
                sec = m.group(1)
                continue
            if not sec or sec.startswith(('.text', '.iram', '.debug', '.eh_frame', '.riscv')):
                continue
            m = re.search(r'\bR_RISCV_\w+\s+([^\s+]+)', ln)
            if m and OBJ_SYM_RE.match(m.group(1)):
                found.add(('(data: ' + sec + ')', m.group(1)))
    return found


def read_table(txt, tag):
    a, b = txt.find('<!-- %s:begin -->' % tag), txt.find('<!-- %s:end -->' % tag)
    if a < 0 or b < 0:
        sys.exit('LINES.md: no markers <!-- %s:begin --> / <!-- %s:end -->' % (tag, tag))
    rows = []
    for row in txt[a:b].splitlines():
        if not row.startswith('|') or row.startswith('|---'):
            continue
        rows.append([c.strip().strip('`') for c in row.strip().strip('|').split('|')])
    return rows[1:]   # without the header


def idf_version(idf):
    try:
        v = subprocess.run(['git', '-C', idf, 'describe', '--tags'], capture_output=True, text=True).stdout.strip()
        if v:
            return v.lstrip('v')
    except OSError:
        pass
    p = os.path.join(idf, 'version.txt')
    return open(p).read().strip().lstrip('v') if os.path.exists(p) else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--main', default=MAIN)
    ap.add_argument('--obj', nargs='*')
    ap.add_argument('--list', default=LIST)
    ap.add_argument('--idf', default=os.environ.get('IDF_DIR', os.path.expanduser('~/esp/esp-idf-v5.5')))
    ap.add_argument('--dump', action='store_true')
    ap.add_argument('--dump-obj', action='store_true')
    ap.add_argument('--dump-forbid', action='store_true')
    ap.add_argument('--dump-nmu', action='store_true')
    ap.add_argument('--elf', default=os.path.normpath(os.path.join(HERE, '..', 'build_c5', 'dposesp.elf')))
    ap.add_argument('--cmake', default=None, help='by default — CMakeLists.txt in the --main folder')
    ap.add_argument('--no-elf', action='store_true', help='without the ELF check (for insertions into a source copy: --obj of its own objects)')
    a = ap.parse_args()
    a.cmake = a.cmake or os.path.join(a.main, 'CMakeLists.txt')
    objs = a.obj if a.obj else sorted(glob.glob(os.path.join(OBJDIR, '*.obj')))
    src = scan_source(a.main)
    fbd = scan_forbidden(a.main)
    if a.dump_forbid:
        for (f, fn, w), n in sorted(fbd.items()):
            print(f'| `{f}` | `{fn}` | `{w}` | {n} | |')
        return 0
    if a.dump:
        for (f, fn, w), n in sorted(src.items()):
            print(f'| `{f}` | `{fn}` | `{w}` | {n} | | |')
        return 0
    if not objs:
        print('REFUSED: no objects of the main component (run ./build.sh c5 first) —', OBJDIR)
        return 1
    obj = scan_obj(objs)
    nmu = scan_nmu(objs)
    if a.dump_nmu:
        for sym in sorted(nmu):
            print(f'| `{sym}` | |')
        return 0
    if a.dump_obj:
        for fn, sym in sorted(obj):
            print(f'| `{fn}` | `{sym}` | |')
        return 0
    txt = open(a.list, encoding='utf-8').read()
    want_src = Counter()
    for c in read_table(txt, 'lines'):
        if len(c) >= 4 and c[3].isdigit():
            want_src[(c[0], c[1], c[2])] += int(c[3])
    want_obj = {(c[0], c[1]) for c in read_table(txt, 'obj') if len(c) >= 2}
    want_fbd = Counter()
    for c in read_table(txt, 'forbid'):
        if len(c) >= 5 and c[3].isdigit() and c[4]:
            want_fbd[(c[0], c[1], c[2])] += int(c[3])
    want_nmu = {c[0] for c in read_table(txt, 'nmu') if c and c[0]}
    want_wrap = sorted(c[0] for c in read_table(txt, 'wrap') if c and c[0])
    if want_wrap != WRAP_FROZEN:
        bad_wrap_doc = ['WRAP: the list in LINES.md §3e %s ≠ the list in the script %s' % (want_wrap, WRAP_FROZEN)]
    else:
        bad_wrap_doc = []
    m = re.search(r'ESP-IDF\s+(v?\d+\.\d+\.\d+)', txt)
    ver = m.group(1).lstrip('v') if m else None
    bad = []
    have = idf_version(a.idf)
    if ver is None:
        bad.append('LINES.md: the ESP-IDF version is not given')
    elif have != ver:
        bad.append(f'ESP-IDF version {have} (in {a.idf}), the list was made for {ver} — redo the list (ESP module spec §5.6 item 2)')
    for k in sorted(set(src) | set(want_src)):
        f, fn, w = k
        if k not in want_src:
            bad.append(f'SOURCE: NEW place, not in the list: {f}: {fn}: {w} ×{src[k]}')
        elif k not in src:
            bad.append(f'SOURCE: in the list, not in the code: {f}: {fn}: {w}')
        elif src[k] != want_src[k]:
            bad.append(f'SOURCE: count: {f}: {fn}: {w} — in the code {src[k]}, in the list {want_src[k]}')
    for k in sorted(obj | want_obj):
        if k not in want_obj:
            bad.append(f'OBJECT: NEW reference to pins, not in the list: {k[0]} → {k[1]}')
        elif k not in obj:
            bad.append(f'OBJECT: in the list, not in the object: {k[0]} → {k[1]}')
    for k in sorted(set(fbd) | set(want_fbd)):
        f, fn, w = k
        if k not in want_fbd:
            bad.append(f'BAN: {w} in {f}: {fn} ×{fbd[k]} — not in the table of allowed places (with a reason)')
        elif k not in fbd:
            bad.append(f'BAN: in the table of allowed places, not in the code: {f}: {fn}: {w}')
        elif fbd[k] != want_fbd[k]:
            bad.append(f'BAN: count: {f}: {fn}: {w} — in the code {fbd[k]}, allowed {want_fbd[k]}')
    for sym in sorted(nmu - want_nmu):
        bad.append(f'EXTERNAL SYMBOL: new {sym} — not in the frozen list (revise the list)')
    for sym in sorted(want_nmu - nmu):
        bad.append(f'EXTERNAL SYMBOL: in the list, not in the objects: {sym}')
    bad += bad_wrap_doc
    if not a.no_elf:
        bad += check_elf(a.elf)
        bad += check_wraps(a.elf, a.cmake, WRAP_FROZEN)
    elif os.path.exists(a.cmake):
        bad += [b for b in check_wraps('/nonexistent', a.cmake, WRAP_FROZEN) if b.startswith('WRAP')]
    if bad:
        print('REFUSED by the "pins" gate:')
        for b in bad:
            print('  -', b)
        print(f'mismatches: {len(bad)}')
        return 1
    print(f'pin gate: source — {sum(src.values())} places ({len(src)} lines), object — {len(obj)} references '
          f'({len(objs)} objects), allowed forbidden places {sum(fbd.values())}, external symbols {len(nmu)}, '
          f'ELF {"not checked (--no-elf)" if a.no_elf else "— early hook, ln_early_init, crash wrappers in place"}; '
          f'0 mismatches, ESP-IDF {have}')
    return 0


if __name__ == '__main__':
    sys.exit(main())

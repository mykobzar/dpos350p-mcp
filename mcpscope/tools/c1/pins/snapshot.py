"""C1-V: comparison of a JTAG SAMPLE snapshot (544-bit chain) with the direction list — pin-check tool requirement 6.

Chain bit i — as the ESP module returns it (`/api/jtag/read?op=0x01&bits=544`, hex low byte first, bit 0 — the low bit of byte 0; the same way
`tools/fpga_pins.py:snap` reads it). Pin control bit: 1 — input (output disabled), 0 — output (BSDL).

Two lists:
  • NEW — for our own FPGA design: from our own list `pinlist.PINS`: in → input, out → output, undescribed → input;
  • STOCK — for the stock FPGA design, taken from the stock design pin analysis — the tool itself is checked with it on the saved
    snapshots `dpos350p/ref/probe/pins_*.npz`.
Port E lines in both — conditioned on the levels of the same snapshot:
  169, 167, 166 — output ⇔ PE1 = 1; 165…158 — output ⇔ PE1 = 1 or PE2 = PE3 = 0 (stock: PE1 = 1 or PE2 = 0, Ch-018); 168 — always input.
JTAG pins 16, 17, 19, 20 are not in the chain: 144 pins are compared."""
from . import pinlist as PL

ANY = 'any'


def _new_list():
    out = {}
    for n, p in PL.PINS.items():
        if n in PL.JTAG_PINS:
            continue
        if p.dir == PL.IO:
            out[n] = 'pe'
        elif p.dir == PL.OUT:
            out[n] = PL.OUT
        else:                                   # in and undescribed
            out[n] = PL.IN
    return out


# Stock FPGA design — from the stock design pin analysis. (pins, direction, source)
_STOCK_GROUPS = [
    (list(PL._ADC.values()), PL.IN, 'stock analysis: "all ADC data lines 1" (input); pin table'),
    (PL._ADC_CLK, PL.OUT, 'stock analysis: ADC clock, column "output (pin)"'),
    (PL._ADC_CLK_RET, PL.IN, 'stock analysis: ADC clock return, column "input (pin)"'),
    (PL._DAC_D + [157], PL.OUT, 'stock analysis: "all DAC lines … 0" (output); "DAC D0…D13", "DAC clock"'),
    ([14, 15, 24, 37, 38, 39, 35, 31, 25, 28, 29, 30, 33, 36], PL.OUT, 'stock analysis: "control 0"; control pin table'),
    ([11, 12, 18, 26, 27, 32, 6, 41], PL.OUT, 'stock analysis "Other pins": 18, 26, 27, 32, 11, 12, 6, 41 — output'),
    ([3, 4, 5, 7, 42, 170, 171], PL.IN, 'stock analysis: 3, 4, 5, 7, 42, 170, 171 — input'),
    ([9, 21, 23, 172, 173, 174], PL.IN, 'stock analysis: "service … normal"; "input"'),
    ([10], PL.OUT, 'stock analysis: "the stock design drives 47 pins … except 8 and 10" (SCL)'),
    ([8], ANY, 'SDA of the protection chip: two-way exchange — "direction bit 10", "constant exchange"; '
               'the stock analysis gives no single direction — not compared'),
    (list(PL.PE_D) + list(PL.PE_C), 'pe', 'stock analysis: the FPGA drives PE0, PE2, PE3 and D while PE1 = 1; outside streaming D: our design — with PE2 = PE3 = 0, stock — with PE2 = 0 (Ch-018)'),
    ([PL.PE1], PL.IN, '"PE1 — the CPU is always the output": input on the FPGA'),
]


def _stock_list():
    out = {}
    for pins, d, _src in _STOCK_GROUPS:
        for n in pins:
            assert n not in out, n
            out[n] = d
    return out


LISTS = {'new': _new_list(), 'stock': _stock_list()}
for _k, _v in LISTS.items():
    assert len(_v) == 144 and set(_v) == set(PL.PINS) - set(PL.JTAG_PINS), _k


def from_hex(h, bits=PL.BSR_LEN):
    """module hex (low byte first) → list of 0/1 of length bits."""
    b = bytes.fromhex(h)
    if len(b) * 8 < bits:
        raise ValueError('snapshot shorter than %d bits: %d bytes' % (bits, len(b)))
    return [(b[i // 8] >> (i % 8)) & 1 for i in range(bits)]


def compare(bits, which='new'):
    """One snapshot → list of discrepancies (dict). Empty list — match."""
    if len(bits) != PL.BSR_LEN:
        return [dict(pin=None, why='snapshot length %d, required %d' % (len(bits), PL.BSR_LEN))]
    exp = LISTS[which]
    P = PL.PINS
    lv = lambda n: int(bits[P[n].dat])                    # noqa: E731 pin level
    out_ = lambda n: int(bits[P[n].ctl]) == 0             # noqa: E731 pin is an output
    pe1, pe2, pe3 = lv(PL.PE1), lv(PL.PE2), lv(PL.PE3)
    bad = []
    for n in sorted(exp):
        e = exp[n]
        if e == ANY:
            continue
        if bits[P[n].ctl] not in (0, 1):
            bad.append(dict(pin=n, why='control bit %d not 0/1' % P[n].ctl))
            continue
        o = out_(n)
        if e == 'pe':
            if n in PL.PE_C:
                want = pe1 == 1
            elif which == 'stock':                        # Ch-018: the stock design drives D with PE2 = 0 and any PE3
                want = pe1 == 1 or pe2 == 0
            else:                                         # our design — stricter: only with PE2 = PE3 = 0
                want = pe1 == 1 or (pe2 == 0 and pe3 == 0)
            why = 'port E with PE1=%d PE2=%d PE3=%d' % (pe1, pe2, pe3)
        else:
            want = e == PL.OUT
            why = 'list: %s' % ('output' if want else 'input')
        if o != want:
            bad.append(dict(pin=n, want='out' if want else 'in', got='out' if o else 'in', ctl_bit=P[n].ctl, why=why))
    return bad


def not_compared(which='new'):
    return sorted(n for n, e in LISTS[which].items() if e == ANY)

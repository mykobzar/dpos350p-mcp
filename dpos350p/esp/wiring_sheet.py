#!/usr/bin/env python3
# A4 sheet "what to solder where": XIAO ESP32-C5 → DPOS350P. Data: docs/04-esp32/3-wiring.md.
import sys
from reportlab.lib import colors
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.units import mm
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import KeepTogether, Paragraph, SimpleDocTemplate, Spacer, Table, TableStyle

F = '/usr/share/fonts/truetype/dejavu/'
pdfmetrics.registerFont(TTFont('D', F + 'DejaVuSans.ttf'))
pdfmetrics.registerFont(TTFont('B', F + 'DejaVuSans-Bold.ttf'))
pdfmetrics.registerFontFamily('D', normal='D', bold='B', italic='D', boldItalic='B')

title = ParagraphStyle('t', fontName='B', fontSize=14, leading=17, spaceAfter=1)
sub = ParagraphStyle('s', fontName='D', fontSize=8.5, leading=11, spaceAfter=4)
head = ParagraphStyle('h', fontName='B', fontSize=10.5, leading=13, spaceBefore=4, spaceAfter=2)
cell = ParagraphStyle('c', fontName='D', fontSize=9, leading=11)
cellb = ParagraphStyle('cb', fontName='B', fontSize=9, leading=11)
th = ParagraphStyle('th', fontName='B', fontSize=8.5, leading=10, textColor=colors.white)
note = ParagraphStyle('n', fontName='D', fontSize=8.5, leading=10.5, leftIndent=9, firstLineIndent=-9, spaceAfter=1.5)
grid = ParagraphStyle('g', fontName='D', fontSize=8.5, leading=10, alignment=1)
gridb = ParagraphStyle('gb', fontName='B', fontSize=8.5, leading=10, alignment=1)
INK, LINE, SOFT, NO = colors.HexColor('#222222'), colors.HexColor('#888888'), colors.HexColor('#e8e8e8'), colors.HexColor('#cfcfcf')


def wiring(rows):
    data = [[Paragraph(x, th) for x in ('XIAO', 'GPIO', 'Line', 'What to fit', 'Where on the scope')]]
    for pad, gpio, line, part, dst in rows:
        data.append([Paragraph(pad, cellb), Paragraph(gpio, cell), Paragraph(line, cellb), Paragraph(part, cell), Paragraph(dst, cellb)])
    t = Table(data, colWidths=[24 * mm, 12 * mm, 26 * mm, 74 * mm, 50 * mm], repeatRows=1)
    t.setStyle(TableStyle([
        ('BACKGROUND', (0, 0), (-1, 0), INK), ('GRID', (0, 0), (-1, -1), 0.5, LINE),
        ('VALIGN', (0, 0), (-1, -1), 'MIDDLE'), ('TOPPADDING', (0, 0), (-1, -1), 1.2), ('BOTTOMPADDING', (0, 0), (-1, -1), 1.8),
        ('LEFTPADDING', (0, 0), (-1, -1), 4), ('RIGHTPADDING', (0, 0), (-1, -1), 3),
    ]))
    return t


def mini(name, rows, used, widths):
    data = [[Paragraph(name, gridb)] + [''] * (len(rows[0]) - 1)]
    for r in rows:
        data.append([Paragraph(x, grid) for x in r])
    t = Table(data, colWidths=widths)
    st = [('SPAN', (0, 0), (-1, 0)), ('GRID', (0, 1), (-1, -1), 0.5, LINE), ('BOX', (0, 0), (-1, -1), 0.8, INK),
          ('BACKGROUND', (0, 0), (-1, 0), SOFT), ('VALIGN', (0, 0), (-1, -1), 'MIDDLE'),
          ('TOPPADDING', (0, 0), (-1, -1), 1.8), ('BOTTOMPADDING', (0, 0), (-1, -1), 2.2), ('LEFTPADDING', (0, 0), (-1, -1), 2), ('RIGHTPADDING', (0, 0), (-1, -1), 2)]
    for (c, r) in used:
        st.append(('BACKGROUND', (c, r), (c, r), NO))
    t.setStyle(TableStyle(st))
    return t


jtag = [
    ('MTDO', '5', 'TCK', '4.7 kΩ to the neighbouring GND pad', 'JTAG, row 3 L'),
    ('MTCK', '4', 'TMS', 'wire (10 kΩ resistor removed)', 'JTAG, row 4 R'),
    ('D2', '25', 'TDI', 'wire', 'JTAG, row 3 R'),
    ('D0', '1', 'TDO', 'wire', 'JTAG, row 4 L'),
]
spi = [
    ('D7', '12', 'CS', '<b>direct, no resistor</b>', 'SPI/FEL, row 3 L'),
    ('D8', '8', 'CLK', '100 Ω in series', 'SPI/FEL, row 3 R'),
    ('D9', '9', 'MISO', '<b>100 Ω in series, mandatory</b>', 'SPI/FEL, row 4 L'),
    ('D10', '10', 'MOSI', '100 Ω in series', 'SPI/FEL, row 4 R'),
    ('D1', '0', 'RESET', '1 kΩ in series (may be omitted)', 'SPI/FEL, row 2 R'),
]
other = [
    ('D3', '7', 'Fan', '100 Ω to the AO3400A gate; 100 kΩ gate → XIAO 3V3; drain — the fan\'s black wire; source — connector (−)', 'fan connector'),
    ('BAT+', '—', 'power', 'fuse of about 1 A at the battery', 'battery + (red)'),
    ('BAT−', '—', 'ground', 'direct', 'battery − (black)'),
    ('VBUS', '—', 'do not connect', 'otherwise the XIAO charger loads the fan line', '—'),
    ('D4, D5', '23, 24', 'SDA, SCL', 'later: 4.7 kΩ to XIAO 3V3 if the sensor module has none', 'sensors'),
]

w = 19 * mm
# The XIAO lies back side up, USB down: view of the board inside the device, BNC at the top. The pads sit between the edge rows; here approximately.
xiao = [
    ['D6 — free', '', '', 'D7 — CS'],
    ['D5 — SCL', '', '', 'D8 — CLK'],
    ['D4 — SDA', 'BAT+', 'BAT−', 'D9 — MISO'],
    ['D3 — fan', 'BOOT', '3V3', 'D10 — MOSI'],
    ['D2 — TDI', 'MTMS', 'MTCK — TMS', '3V3'],
    ['D1 — RESET', 'EN', 'GND', 'GND'],
    ['D0 — TDO', 'MTDI', 'MTDO — TCK', 'VBUS — no'],
]
xt = mini('XIAO in the device: back side up, USB at the bottom, BNC at the top', xiao, [(1, 3), (2, 3), (1, 4), (1, 5), (1, 6), (1, 7), (2, 3), (3, 5)], [29 * mm, 15 * mm, 21 * mm, 28 * mm])
xt.setStyle(TableStyle([('SPAN', (1, 1), (2, 2)), ('BACKGROUND', (1, 4), (1, 7), NO), ('BOX', (1, 4), (2, 7), 1.1, INK)]))
maps = Table([[
    xt,
    mini('SPI/FEL (BNC at the top)', [['GND', 'GND'], ['no!', 'RESET'], ['CS', 'CLK'], ['MISO', 'MOSI']], [(0, 2)], [w, w]),
    mini('JTAG at the FPGA (BNC at the top)', [['GND', 'GND'], ['no!', 'no!'], ['TCK', 'TDI'], ['TDO', 'TMS']], [(0, 2), (1, 2)], [w, w]),
]], colWidths=[97 * mm, 44.5 * mm, 44.5 * mm])
maps.setStyle(TableStyle([('VALIGN', (0, 0), (-1, -1), 'TOP'), ('LEFTPADDING', (0, 0), (-1, -1), 0), ('RIGHTPADDING', (0, 0), (-1, -1), 0)]))

warn = [
    '• Do not touch the grey cells: FPGA power (JTAG row 2), the 3.3 V contact on SPI/FEL, on the XIAO — EN, MTMS, MTDI, BOOT.',
    '• The XIAO is glued face side to the screen, the edge contacts 4 mm from it. Do not press the wires against the screen.',
    '• <b>GND next to EN:</b> a bridge holds the ESP in reset. <b>MTCK next to MTMS:</b> do not short.',
    '• Do not connect XIAO 3V3 to the device; pull-ups to XIAO 3V3 are fine. Resistor on the back pads: 0805, pitch about 2.5 mm.',
    '• The JTAG wires are long: run them along the board together with a ground wire from the JTAG header (row 1), fix with glue or Kapton.',
    '• USB into the XIAO with BAT+ connected: charges the device battery at 200 mA. Do not leave it for long.',
]
check = [
    '☑ Measured: JTAG 2 L — 3 V, 2 R — 1.2 V; SPI/FEL 2 L — 3.09 V; battery minus — GND: 0 Ω; sleep current 0.01 mA.',
    '☑ The ESP module sleeps when the device is switched off and wakes when it is switched on.',
    '☑ SS34 diode across the fan: cathode to the red wire, anode to the AO3400A drain.',
]

doc = SimpleDocTemplate(sys.argv[1], pagesize=A4, leftMargin=12 * mm, rightMargin=12 * mm, topMargin=8 * mm, bottomMargin=6 * mm,
                        title='XIAO ESP32-C5 → DPOS350P: what to solder where', author='fnirsi')
story = [
    Paragraph('XIAO ESP32-C5 → FNIRSI DPOS350P: what to solder where', title),
    Paragraph('Header rows are counted top to bottom with the BNC at the top, columns L/R. Source: docs/04-esp32/3-wiring.md, 2026-11-05.', sub),
    maps,
    Paragraph('JTAG header at the FPGA', head), wiring(jtag),
    Paragraph('SPI/FEL header at the CPU', head), wiring(spi),
    Paragraph('Fan, power, sensors', head), wiring(other),
    KeepTogether([Paragraph('Caution', head)] + [Paragraph(x, note) for x in warn]),
    KeepTogether([Paragraph('Check', head)] + [Paragraph(x, note) for x in check]),
]
doc.build(story)

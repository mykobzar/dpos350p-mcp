# Licence of the raster sets

The files `fng/fnr-u_*.fng`, `fng2/fnr-u_*_2.fng`, `c/fn_font_*.c`, `c/fn_font2_*.c` (and their subsets) are a
**Modified Version** of the font *Ubuntu Condensed Regular*, Copyright 2010, 2011 Canonical Ltd., and are distributed
under the **Ubuntu Font Licence, Version 1.0**. The full text is in `src/Ubuntu-LICENCE.txt`; it must travel with the
sets.

Name of this Modified Version: **Ubuntu Condensed derivative FNR-U**.
The licence asks that a renamed derivative keeps the words "Ubuntu Condensed derivative" in its name; keep them if you
rename the sets.

What was changed: the outlines were converted to grey bitmaps at six fixed sizes (FreeType 2.13.3, auto-hinter);
digits, signs and the point were placed in fixed cells; a sub-set of the signs was kept; at 15 px the dots of ї and Ї
were moved one pixel apart. `build_fonts.py` is the complete record of the change.

A device that shows text in these sets does not have to be published under the font licence (the licence says so for
documents made with the font); the sets themselves, whenever they are passed on, stay under it.

The arrows (`fnr-arrows_*`, `fn_arrows*.c`) and pictograms (`fn_icons.c`) are own drawings and not covered by the
font licence.

This is a reading of the licence text, not legal advice.

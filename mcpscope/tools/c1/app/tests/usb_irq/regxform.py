"""P-9 C14: copy of usb_musb.c for the x86 harness — every register access becomes a model call.

REGn(a) = v → hw_wrn(a, v); REGn(a) op= v → hw_wrn(a, hw_rdn(a) op (v)); other REGn(a) → hw_rdn(a). The driver text is
otherwise unchanged (check: number of replacements = number of REG in the source; no REG left)."""
import re
import sys

TOK = re.compile(r'\bREG(8|16|32)\(')


def close_paren(s, i):
    """s[i] == '(' → index of the matching ')'."""
    d = 0
    for k in range(i, len(s)):
        if s[k] == '(':
            d += 1
        elif s[k] == ')':
            d -= 1
            if d == 0:
                return k
    raise ValueError('no matching parenthesis')


def stmt_end(s, i):
    """end of the assignment expression: ';' or ',' / ')' at depth zero."""
    d = 0
    for k in range(i, len(s)):
        c = s[k]
        if c in '([{':
            d += 1
        elif c in ')]}':
            if d == 0:
                return k
            d -= 1
        elif c in ';,' and d == 0:
            return k
    raise ValueError('no end of expression')


def xform(s):
    out, i, n = [], 0, 0
    while True:
        m = TOK.search(s, i)
        if not m:
            out.append(s[i:])
            break
        out.append(s[i:m.start()])
        w = m.group(1)
        lp = m.end() - 1
        rp = close_paren(s, lp)
        arg, na = xform(s[lp + 1:rp])
        n += na
        j = rp + 1
        while j < len(s) and s[j] in ' \t':
            j += 1
        op = None
        if s.startswith('=', j) and not s.startswith('==', j):
            op, j2 = '', j + 1
        elif s[j:j + 2] in ('|=', '&=', '^=', '+=', '-='):
            op, j2 = s[j], j + 2
        if op is None:
            out.append('hw_rd%s(%s)' % (w, arg))
            i = rp + 1
        else:
            e = stmt_end(s, j2)
            val, nv = xform(s[j2:e])
            n += nv
            val = val.strip()
            if op:
                val = 'hw_rd%s(%s) %s (%s)' % (w, arg, op, val)
            out.append('hw_wr%s(%s, %s)' % (w, arg, val))
            i = e
        n += 1
    return ''.join(out), n


def host_asm(src):
    """ARM-only inline asm (fifo_copy_ldm: LDM burst to the FIFO; not on the data-job path) → the same words in C."""
    a = src.index('\t\t__asm__ volatile(\n\t\t\t"1:\tldmia')
    b = src.index('"cc", "memory");', a) + len('"cc", "memory");')
    return src[:a] + '\t\tfor (u32 k = 0; k < 8 * blocks; k++)\n\t\t\t*f = *s++;' + src[b:]


if __name__ == '__main__':
    src = host_asm(open(sys.argv[1], encoding='utf-8').read())
    t, n = xform(src)
    assert n == len(TOK.findall(src)), (n, len(TOK.findall(src)))
    assert not TOK.search(t)
    open(sys.argv[2], 'w', encoding='utf-8').write(t)
    print(n)

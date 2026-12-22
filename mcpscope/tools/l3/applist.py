"""L3-V: PROPOSED layout of the APP_LIST (0x0510) response for app folders. The spec gives only the contents ("folder name, state,
name, text, version, whether there is an icon, design kinds, damage reason"); the bytes are not defined. All in one place, kept in step with
the loader (L3-A). The start of the response matches r7j (`patch/plugin/launcher.c:475`: u8 n, u8 state, then items), so that the old
header parser does not break; the item body is extended.

  u8  n            number of items
  u8  status       as in r7j (loader state)
  n × item:
      u8   flags       bit 0: the "factory mode" item (Standard); bit 4 (0x10, loader 2.5.0): a stock-patch folder (a variant of the
                         factory firmware: no FPGA designs, after APP_START the loader link is gone until power-off); others 0
      lstr name        name for the menu (for a non-app and "not fully installed": the folder name)
      lstr path        "/apps/<NAME>" ('' for factory mode)
      u8   state       0 whole, 1 whole-design unavailable, 2 not fully installed, 3 damaged, 4 not an app
      u8   reason      0 none, 1 APP.INF does not parse, 2 no firmware, 3 length, 4 CRC, 5 firmware header, 6 design unavailable
      u8   has_icon    0/1 (icon present, 4608 bytes, sum matched)
      lstr text
      lstr version
      u8   n_designs ; n_designs × lstr design kind ; lstr design_default
  lstr = u8 length + bytes (ASCII)
"""
import struct

APP_LIST = 0x0510


def lstr(s):
    b = s.encode('ascii', 'replace')[:255]
    return bytes([len(b)]) + b


F_STOCK_PATCH = 0x10                    # loader 2.5.0 ldr_apps.h AF_STOCK_PATCH


class Item:
    def __init__(self, name, path, state, reason=0, icon=False, text='', version='', designs=(), default='', flags=0):
        self.name, self.path, self.state, self.reason, self.icon = name, path, state, reason, icon
        self.text, self.version, self.designs, self.default, self.flags = text, version, tuple(designs), default, flags

    @property
    def folder(self):
        return self.path.rsplit('/', 1)[-1] if self.path else ''

    def __repr__(self):
        return 'Item(%s, state=%d, reason=%d)' % (self.path or self.name, self.state, self.reason)


def pack(items, status=0):
    out = bytearray([len(items), status])
    for it in items:
        out += bytes([it.flags]) + lstr(it.name) + lstr(it.path) + bytes([it.state, it.reason, 1 if it.icon else 0])
        out += lstr(it.text) + lstr(it.version) + bytes([len(it.designs)])
        for d in it.designs:
            out += lstr(d)
        out += lstr(it.default)
    return bytes(out)


def parse(raw):
    """-> (status, [Item]). ValueError if the response does not follow this layout."""
    try:
        n, status, k, items = raw[0], raw[1], 2, []

        def rd():
            nonlocal k
            ln = raw[k]
            s = raw[k + 1:k + 1 + ln]
            if len(s) != ln:
                raise IndexError
            k += 1 + ln
            return s.decode('ascii', 'replace')
        for _ in range(n):
            flags = raw[k]
            k += 1
            name, path = rd(), rd()
            state, reason, icon = raw[k], raw[k + 1], raw[k + 2]
            k += 3
            text, version = rd(), rd()
            nd = raw[k]
            k += 1
            designs = [rd() for _ in range(nd)]
            default = rd()
            items.append(Item(name, path, state, reason, bool(icon), text, version, designs, default, flags))
        if k != len(raw):
            raise ValueError('extra bytes at the end of APP_LIST (%d)' % (len(raw) - k))
        return status, items
    except (IndexError, struct.error):
        raise ValueError('APP_LIST truncated or not in the layout') from None

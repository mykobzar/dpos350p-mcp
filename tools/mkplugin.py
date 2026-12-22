#!/usr/bin/env python3
"""Pack / check the stage-1 plugin file /DPOSMCP.BIN (dpos350p/docs/22_plugin_plan.md step 2).

Usage:
  mkplugin.py pack  plugin.bin plugin.syms OUT.BIN [--flags N]          the launcher/plugin /DPOSMCP.BIN (header v1)
  mkplugin.py app   app.bin app.syms OUT.BIN --name NAME [--flags N]     an application for /apps (header v2, 23_launcher_plan L1)
  mkplugin.py check FILE.BIN

v1: 32-byte header (struct plugin_hdr in patch/loader/loader.c, little-endian) + payload loaded at 0x43100000.
    `check` repeats every condition of the stage-0 loader's try_load(), so a file that passes here is accepted on the device.
v2: the same 32 bytes with hdr_version 2 and the app's own load address, then char name[32] (UTF-8, NUL-padded), then the
    payload. Apps live in APP_LO..APP_HI; flags bit 0 = "takes over" (never returns to the firmware main loop).
"""
import struct
import sys

MAGIC = 0x50434D44              # "DMCP"
HDR_VERSION = 1
LOAD = 0x43100000
MAX_SIZE = 0x00800000           # PLUGIN_MAX in loader.c
SNAP_BASE = 0x43200000          # plugin.ld: code+data+bss must end below the snapshot area
FW_TAG = 0x20250619
HDR = struct.Struct("<8I")      # magic, hdr_version, load_addr, size, entry, sum, fw_tag, flags
APP_VERSION = 2
APP_NAME_LEN = 32
APP_LO, APP_HI = 0x43800000, 0x43FF0000   # app region (code + data + bss + heap); 23_launcher_plan.md L1
APP_FLAG_TAKES_OVER = 1
FIELDS = ("magic", "hdr_version", "load_addr", "size", "entry", "sum", "fw_tag", "flags")


def word_sum(payload):
    return sum(struct.unpack("<%dI" % (len(payload) // 4), payload)) & 0xFFFFFFFF


def read_syms(path):
    """`nm -n` output → {name: address}."""
    syms = {}
    for line in open(path):
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)
    return syms


def pack(payload, entry, flags=0):
    payload = payload + b"\0" * (-len(payload) % 4)
    hdr = HDR.pack(MAGIC, HDR_VERSION, LOAD, len(payload), entry, word_sum(payload), FW_TAG, flags)
    data = hdr + payload
    errors = check(data)
    if errors:
        raise ValueError("; ".join(errors))
    return data


def pack_app(payload, entry, load, name, flags=0):
    payload = payload + b"\0" * (-len(payload) % 4)
    raw = name.encode("utf-8")
    if not raw or len(raw) >= APP_NAME_LEN:
        raise ValueError("name must be 1..%d bytes of UTF-8" % (APP_NAME_LEN - 1))
    hdr = HDR.pack(MAGIC, APP_VERSION, load, len(payload), entry, word_sum(payload), FW_TAG, flags)
    data = hdr + raw.ljust(APP_NAME_LEN, b"\0") + payload
    errors = check(data)
    if errors:
        raise ValueError("; ".join(errors))
    return data


def app_name(data):
    return data[HDR.size:HDR.size + APP_NAME_LEN].split(b"\0")[0].decode("utf-8", "replace")


def check_app(data):
    """Header v2 (/apps/*.BIN), checked by the launcher the same way stage 0 checks the launcher."""
    if len(data) < HDR.size + APP_NAME_LEN:
        return ["file shorter than the 64-byte app header"]
    h = dict(zip(FIELDS, HDR.unpack_from(data)))
    payload = data[HDR.size + APP_NAME_LEN:]
    errors = []
    if h["magic"] != MAGIC:
        errors.append("magic %#x != 'DMCP'" % h["magic"])
    if h["load_addr"] & 3 or not APP_LO <= h["load_addr"] < APP_HI:
        errors.append("load_addr %#x not in app region %#x..%#x" % (h["load_addr"], APP_LO, APP_HI))
    if h["size"] == 0 or h["size"] & 3 or h["load_addr"] + h["size"] > APP_HI:
        errors.append("size %#x: empty, not a multiple of 4, or past %#x" % (h["size"], APP_HI))
    if h["entry"] >= h["size"]:
        errors.append("entry %#x outside payload (size %#x)" % (h["entry"], h["size"]))
    if not app_name(data):
        errors.append("empty name")
    if len(payload) < h["size"]:
        errors.append("payload truncated: %d < %d bytes" % (len(payload), h["size"]))
    elif not errors and word_sum(payload[:h["size"]]) != h["sum"]:
        errors.append("sum mismatch")
    if h["fw_tag"] != FW_TAG:
        errors.append("fw_tag %#x != %#x" % (h["fw_tag"], FW_TAG))
    if len(payload) > h["size"]:
        errors.append("%d trailing bytes after payload" % (len(payload) - h["size"]))
    return errors


def check(data):
    """→ list of problems (empty = stage 0 will load it). Mirrors try_load() in patch/loader/loader.c.
    A v2 header (application) is checked by check_app()."""
    if len(data) < HDR.size:
        return ["file shorter than the 32-byte header"]
    if HDR.unpack_from(data)[1] == APP_VERSION:
        return check_app(data)
    h = dict(zip(FIELDS, HDR.unpack_from(data)))
    payload = data[HDR.size:]
    errors = []
    if h["magic"] != MAGIC:
        errors.append("magic %#x != 'DMCP'" % h["magic"])
    if h["load_addr"] != LOAD:
        errors.append("load_addr %#x != %#x" % (h["load_addr"], LOAD))
    if h["size"] == 0 or h["size"] > MAX_SIZE:
        errors.append("size %#x not in 1..%#x" % (h["size"], MAX_SIZE))
    if h["size"] & 3:
        errors.append("size %#x not a multiple of 4" % h["size"])
    if h["entry"] >= h["size"]:
        errors.append("entry %#x outside payload (size %#x)" % (h["entry"], h["size"]))
    if len(payload) < h["size"]:
        errors.append("payload truncated: %d < %d bytes" % (len(payload), h["size"]))
    elif not errors and word_sum(payload[:h["size"]]) != h["sum"]:
        errors.append("sum mismatch")
    # not checked by stage 0, but wrong values mean a build/packing mistake
    if h["hdr_version"] != HDR_VERSION:
        errors.append("hdr_version %d != %d" % (h["hdr_version"], HDR_VERSION))
    if h["fw_tag"] != FW_TAG:
        errors.append("fw_tag %#x != %#x" % (h["fw_tag"], FW_TAG))
    if len(payload) > h["size"]:
        errors.append("%d trailing bytes after payload" % (len(payload) - h["size"]))
    return errors


def pack_files(bin_path, syms_path, out_path, flags=0):
    payload = open(bin_path, "rb").read()
    syms = read_syms(syms_path)
    for name in ("plugin_init", "__load_end", "__bss_end"):
        if name not in syms:
            raise ValueError("symbol %s missing in %s" % (name, syms_path))
    if syms["__load_end"] - LOAD != len(payload):
        raise ValueError("plugin.bin is %d bytes but __load_end says %d (stale build?)"
                         % (len(payload), syms["__load_end"] - LOAD))
    if syms["__bss_end"] > SNAP_BASE:
        raise ValueError("__bss_end %#x overlaps the snapshot area %#x" % (syms["__bss_end"], SNAP_BASE))
    data = pack(payload, syms["plugin_init"] - LOAD, flags)
    open(out_path, "wb").write(data)
    return data, syms


def pack_app_files(bin_path, syms_path, out_path, name, flags=0):
    payload = open(bin_path, "rb").read()
    syms = read_syms(syms_path)
    for sym in ("plugin_init", "__load_start", "__load_end", "__bss_end"):
        if sym not in syms:
            raise ValueError("symbol %s missing in %s" % (sym, syms_path))
    load = syms["__load_start"]
    if syms["__load_end"] - load != len(payload):
        raise ValueError("app.bin is %d bytes but the symbols say %d (stale build?)" % (len(payload), syms["__load_end"] - load))
    if syms["__bss_end"] > APP_HI:
        raise ValueError("__bss_end %#x past the app region end %#x" % (syms["__bss_end"], APP_HI))
    data = pack_app(payload, syms["plugin_init"] - load, load, name, flags)
    open(out_path, "wb").write(data)
    return data, syms


def main(argv):
    if len(argv) >= 5 and argv[1] == "app":
        if "--name" not in argv:
            sys.exit("app needs --name")
        flags = int(argv[argv.index("--flags") + 1], 0) if "--flags" in argv else 0
        data, syms = pack_app_files(argv[2], argv[3], argv[4], argv[argv.index("--name") + 1], flags)
        h = dict(zip(FIELDS, HDR.unpack_from(data)))
        print("%s: app %r, load %#x, payload %d bytes, entry +%#x, flags %#x, bss end %#x" % (
            argv[4], app_name(data), h["load_addr"], h["size"], h["entry"], h["flags"], syms["__bss_end"]))
        return 0
    if len(argv) >= 5 and argv[1] == "pack":
        flags = int(argv[argv.index("--flags") + 1], 0) if "--flags" in argv else 0
        data, syms = pack_files(argv[2], argv[3], argv[4], flags)
        h = dict(zip(FIELDS, HDR.unpack_from(data)))
        print("%s: payload %d bytes, entry +%#x, sum %08x, bss %#x..%#x" % (
            argv[4], h["size"], h["entry"], h["sum"], syms.get("__bss_start", 0), syms["__bss_end"]))
        return 0
    if len(argv) == 3 and argv[1] == "check":
        data = open(argv[2], "rb").read()
        errors = check(data)
        if errors:
            for e in errors:
                print("ERROR:", e)
            return 1
        h = dict(zip(FIELDS, HDR.unpack_from(data)))
        print("OK: %s %spayload %d bytes, load %#x, entry +%#x, sum %08x, fw_tag %08x, flags %#x" % (
            argv[2], "app %r, " % app_name(data) if h["hdr_version"] == APP_VERSION else "", h["size"], h["load_addr"],
            h["entry"], h["sum"], h["fw_tag"], h["flags"]))
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))

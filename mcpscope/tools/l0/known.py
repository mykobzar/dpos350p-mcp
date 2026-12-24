"""Known sums for returning to the current system (per the spec). Data only, reads nothing from the device.

Full sums were computed from the files on the PC on 2026-11-21; the truncated ones from the spec (`7445f753…9037`, `b2254242…6a1e`,
`591f9bca…6774`) match them (checked by a test).
"""

# path on the disk (case-insensitive) -> (label, {full sum: source})
KNOWN = {
    "/DPOSMCP.BIN": ("loader launcher8 r7j",
                     {"7445f753e7764d0f8f8e44312f9a53d8836e438b56df489ddf3c3ec99f709037":
                      "patch/build/DPOSMCP-launcher8-r7j.BIN"}),
    "/apps/BARE.BIN": ("app Bare r8c",
                       {"b2254242bb95b466c324a8a724afb29d1a786c35181896604b885d9a6f406a1e":
                        "patch/build/releases/r8c/BARE.BIN"}),
    "/fpga/0000C2DA.bin": ("FPGA design 0xC2DA",
                           {"591f9bca774153ba6535e2a99d5395be4178686a9c6c06e5e67d13d045996774":
                            "patch/build/fpga/scope8_c2da.bin"}),
    "/cal/00112233445566778899AABBCCDDEEFF_0000C2DA.cal": (
        "calibration for FPGA design 0xC2DA (two earlier copies on the PC, different; which one equals the file on the device — decided by L0)",
        {"654110d5970e42b541dfece9d1eed27e537f056dc0939d5f6d451633534715d4":
         "patch/build/rollback/20261119-181106-cal_00112233445566778899AABBCCDDEEFF_0000C2DA.cal",
         "8478b97c12ff5c801b7ba0dc2cb71a005e6a234fd8b7806b23088ca05e7a91aa":
         "patch/build/rollback/20261119-181305-cal_00112233445566778899AABBCCDDEEFF_0000C2DA.cal"}),
}

# truncated sums as printed in the spec (prefix, suffix) — to check the data itself
S6_TRUNCATED = {
    "/DPOSMCP.BIN": ("7445f753", "9037"),
    "/apps/BARE.BIN": ("b2254242", "6a1e"),
    "/fpga/0000C2DA.bin": ("591f9bca", "6774"),
}


def lookup(path):
    """The KNOWN entry for a path on the disk, case-insensitive, or None."""
    p = path.lower()
    for k, v in KNOWN.items():
        if k.lower() == p:
            return k, v
    return None


def verdict(path, sha):
    """('MATCH'|'DIFFERS'|'UNLISTED', explanation)."""
    hit = lookup(path)
    if hit is None:
        return "UNLISTED", "not in the list of known files"
    _, (label, sums) = hit
    if sha in sums:
        return "MATCH", f"{label}: equal to {sums[sha]}"
    return "DIFFERS", f"{label}: not equal to any known sum ({', '.join(s[:8] for s in sums)})"

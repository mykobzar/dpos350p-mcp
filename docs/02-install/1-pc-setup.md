# Prepare the PC

Set up the Linux PC for the install: Python tools, USB access, and your own copy of the official update file. The ARM
toolchain is optional: the install uses prebuilt files. Nothing here touches the device.

**Needs:** a Linux PC with internet access, `sudo` rights.

Run every command from the repository root.

## 1. The PC

- **Linux.** The tools were run on Debian (x86-64) with Python 3.13 and the host `gcc` 14.2. Other systems were not
  tried ❓.
- A USB-C cable to the device. The device has **one** USB port, used either for charging or for data.

## 2. Python packages

| Package | Version | Needed for |
|---|---|---|
| `unicorn` | 2.1.4 | stage-0 emulation (`tools/make_stage0_iso.py`, `host/tests/test_stage0_emu.py`, `tools/plugin_emu.py`) |
| `capstone` | 5.0.9 | pin check of listings (`mcpscope/loader/check/pincheck/`) |
| `pytest` | 9.1.1 | all tests |
| `pyusb` | 1.3.1 | USB link to the loader (`host/dposlib/transport.py`) |
| `numpy` | 2.5.4 | imported by the PC library `host/dposlib/client.py` |

1. Install the system library for `pyusb`:
   ```sh
   sudo apt install libusb-1.0-0
   ```
2. Create a virtual environment in the repository root and install the packages:
   ```sh
   python3 -m venv .venv
   .venv/bin/pip install unicorn==2.1.4 capstone==5.0.9 pytest==9.1.1 pyusb==1.3.1 numpy==2.5.4
   ```
   Expected: `pip` ends with `Successfully installed …` and names the five packages.

The MCP server needs more packages; they are listed in `host/requirements.txt`
([../06-mcp/install.md](../06-mcp/install.md)).

## 3. USB access without root

The loader and the apps show up as USB device **`8888:2222`**, vendor class, product string "FNIRSI DPOS350P MCP".
No kernel driver binds to it. The rule file [`host/udev/70-dpos350p.rules`](../../host/udev/70-dpos350p.rules) lets
your user open it and keeps ModemManager away from it:

```text
SUBSYSTEM=="usb", ATTR{idVendor}=="8888", ATTR{idProduct}=="2222", MODE="0660", GROUP="plugdev", ENV{ID_MM_DEVICE_IGNORE}="1", TEST=="power/control", ATTR{power/control}="on"
```

1. Install the rule:
   ```sh
   sudo cp host/udev/70-dpos350p.rules /etc/udev/rules.d/
   sudo udevadm control --reload && sudo udevadm trigger
   ```
2. Make sure your user is in the `plugdev` group:
   ```sh
   id -nG | grep -w plugdev
   ```
   If nothing is printed: `sudo usermod -aG plugdev $USER`, then log out and in again.

`power/control = on` keeps the kernel from suspending the device between transfers.

In stock **"USB connect"** mode the device is a normal USB disk instead: **`0483:5720`**, "XTQKJ V3S Disk". That needs
no rule.

## 4. ARM toolchain

The install itself does not need the toolchain: the stage-0 loader and the test program for the emulation are
prebuilt in `release/stage0/`. You need it only to rebuild them yourself or to build the loader and apps
([../08-develop/loader-build.md](../08-develop/loader-build.md)).

Use **Arm GNU Toolchain 14.2.Rel1, `x86_64` host, `arm-none-eabi` target**, exactly this version. The pin checks
rebuild an image and compare it byte for byte, so another compiler gives another image.

1. Download `arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi.tar.xz` from developer.arm.com (Arm GNU Toolchain
   downloads).
2. Unpack it where the scripts look for it:
   ```sh
   mkdir -p ~/opt
   tar -C ~/opt -xf arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi.tar.xz
   ~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-gcc --version | head -1
   ```
   Expected: `arm-none-eabi-gcc (Arm GNU Toolchain 14.2.Rel1 (Build arm-14.52)) 14.2.1 20241119`.

The `build.sh` scripts accept another prefix through the `TC` environment variable. The pin-check scripts ignore `TC`;
they use the path above, or the toolchain root in `ARM_TC` (`tools/armtc.py`). The checks also compile small C models
with the host `gcc`.

## 5. The official update file

This repository contains no FNIRSI firmware. You supply the official file yourself.

1. Download the archive `DPOS350P_Firmware_file.zip` from the FNIRSI "Manuals & Firmwares" page for the DPOS350P and
   unpack it. It contains **`DPOS350P-FNIRSI-2025619.iso`** (stock firmware of 2025-06-19).
2. Check that you have exactly the file the patch is made for:
   ```sh
   sha256sum DPOS350P-FNIRSI-2025619.iso
   .venv/bin/python tools/fnirsi_iso.py DPOS350P-FNIRSI-2025619.iso
   ```
   Expected:
   ```text
   6635ddd661fa6aa6a36672c1428e74d0f78913a24fd5a425cebedff0acefd58c  DPOS350P-FNIRSI-2025619.iso
   OK   DPOS350P-FNIRSI-2025619.iso model=DPOS350P size=0xe7856
   ```
   `tools/fnirsi_iso.py` recomputes the checksum footer that the stock updater checks
   ([../09-reference/boot-and-flash.md](../09-reference/boot-and-flash.md)).

   If the hash is different, **stop**. `tools/mkpatch.py` refuses any other file, and nothing here was checked against
   another firmware version.

   The install puts this firmware, the stock firmware of 2025-06-19, with stage 0 added on your device, in place of
   whatever version the device has now.
3. Put the file where the tools expect it:
   ```sh
   mkdir -p dpos350p/fw
   cp DPOS350P-FNIRSI-2025619.iso dpos350p/fw/
   ```

Keep the original file. It is also your way back to the stock firmware ([5-uninstall.md](5-uninstall.md)).

Next: [2-backup.md](2-backup.md)

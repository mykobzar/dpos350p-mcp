# Install the loader

Copy the loader file, and with it the app Service, to the device disk and start the device into the loader menu for
the first time.

**Needs:** stage 0 on the device ([3-stage0.md](3-stage0.md)) and the oscilloscope screen back after that update;
battery at least 40 %; a backup of the internal disk ([2-backup.md](2-backup.md)).

> **Warning.** If the device does not show the loader menu afterwards, power on while touching the screen: you get the
> stock firmware, and you can fix or delete the file through "USB connect". On the disk, change only the files named
> on this page: the other files are the device's own data, your captures and, in `/apps`, other apps and their
> calibration files.

There are two ways. Way A needs only a file manager and a browser. Way B uses the command line of a Linux PC and the
files of this repository. Both leave the same files on the disk.

## Way A: copy the starter pack

The starter pack is one zip archive, `dpos350p-starter-3.0.0.zip`. Its content is laid out as on the device disk:

| In the archive | What it is |
|---|---|
| `DPOSMCP.BIN` | the loader 3.0.0, the same file as `release/loader/DPOSMCP.BIN` |
| `apps/SERVICE/` | the app Service 1.0, the same files as `release/SERVICE/` ([../03-loader/service.md](../03-loader/service.md)) |
| `STARTER.TXT` | these steps in short and the sha256 of every file. It does not have to be on the device and does no harm there |

No FNIRSI file is in it.

How each PC action below is done on your system: [windows.md](windows.md#copy-the-starter-pack),
[macos.md](macos.md#copy-the-starter-pack).

1. Download the archive from step 3 of the [browser page](https://mykobzar.github.io/dpos350p-mcp/). To check the
   download, choose the archive under "Check a file" on that page. Expected:
   `This is the starter pack dpos350p-starter-3.0.0.zip (loader 3.0.0 and Service 1.0).`
2. Unpack the archive on the PC. If the PC makes a folder named `dpos350p-starter-3.0.0`, the things to copy are
   inside that folder.
3. Power the device on and open **System → "USB connect"**. Connect the cable. The device's disk appears on the PC.
4. Copy the file `DPOSMCP.BIN` and the folder `apps` to the **top level** of that disk, not into a folder.
   - Leave everything else on the disk as it is.
   - If the disk already has a folder `apps`, open it and copy the folder `SERVICE` into it. **Never let the PC
     replace the whole folder `apps`:** that would delete the other apps and their calibration files.
   - If the disk already has `DPOSMCP.BIN` or `apps/SERVICE` from an earlier version, the copy replaces them and keeps
     no copy of the old ones. Copy the old ones to the PC first, or use the installer, which keeps them for you:
     [../03-loader/update.md](../03-loader/update.md) for the loader, [../03-loader/apps.md](../03-loader/apps.md) for
     the app.
5. Eject the disk on the PC ("Eject", "Safely remove") and wait until the PC says it is done. Only then is everything
   written to the device.
6. Check the copy. Connect the disk again, and on the browser page choose `DPOSMCP.BIN` **from the device disk** under
   "Check a file". Expected: `This is release/loader/DPOSMCP.BIN.` A file checked before the disk was ejected is
   answered from the PC's memory and says nothing about the copy on the device. After any other answer, copy the file
   again; do not start the device with it. The files in `apps/SERVICE` can be checked the same way; the loader checks
   the program itself before it starts the app. Eject the disk again.
7. Leave "USB connect" on the device screen, unplug the cable, and power off and on **without touching the screen**.
8. Expected: the stock screen appears first. After about 1.6 s stage 0 starts the loader, and the **loader menu**
   appears, with `Loader 3.0.0` in its top left corner and the tiles "Standard" and "Service"
   ([../03-loader/menu.md](../03-loader/menu.md)). One touch on a tile starts it.

### What happens if the copy was not complete

| On the disk | What the device does |
|---|---|
| `DPOSMCP.BIN` missing, empty, cut short, or with a damaged body | stage 0 skips it; the stock oscilloscope starts as before |
| `DPOSMCP.BIN` with a damaged header | it **may run garbage** ([3-stage0.md](3-stage0.md#what-stage-0-does-with-a-broken-loader-file)); this is what the check in step 6 is for. The way out: touch the screen at power-on |
| `apps/SERVICE/APP.BIN` missing, cut short or damaged | the menu shows the tile with the reason and does not start it: the loader compares the length and the CRC-32 of the program with `APP.INF` every time it shows the menu, and again before the start |
| `apps/SERVICE/APP.INF` damaged | the same: the tile shows the reason and does not start |
| the icon or the description text missing or damaged | the tile is drawn without it; the app starts |
| `apps/SERVICE/APP.INF` missing | the tile shows `Not fully installed` and does not start |
| extra files a PC adds (`System Volume Information`, `.DS_Store`, names starting with `._`) | ignored: stage 0 opens only `/DPOSMCP.BIN`, and the loader reads only the files that an `APP.INF` names |

In each of these cases copy the files again.

## Way B: with the command line

### 1. Check the loader file

Use the prebuilt loader 3.0.0, `release/loader/DPOSMCP.BIN`, or your own build
([../08-develop/loader-build.md](../08-develop/loader-build.md)).

```sh
.venv/bin/python tools/mkplugin.py check release/loader/DPOSMCP.BIN
sha256sum release/loader/DPOSMCP.BIN
```

Expected: a line starting with `OK: release/loader/DPOSMCP.BIN payload 142816 bytes, load 0x43100000`, and the sha256
`9d3e69cb4d8d68831f856606855769fa3036b826f0d69cf3aefa5d41b546f2a8` (142 848 bytes, build string `mcpscope-ldr70`).
`check` repeats every condition stage 0 applies; a file that passes it is accepted by stage 0.

If the hash of your own build differs, your toolchain or sources differ. Do not install that file until you know why.

### 2. Copy it to the disk

1. Power on and open **System → "USB connect"**. Connect the cable and mount the disk:
   ```sh
   sudo mkdir -p /mnt/dpos
   sudo mount -o rw,uid=$(id -u) /dev/sdX1 /mnt/dpos
   ```
2. Copy the loader to the root as `DPOSMCP.BIN` and unmount the disk, so that everything is written to the device:
   ```sh
   cp release/loader/DPOSMCP.BIN /mnt/dpos/DPOSMCP.BIN
   sync && sudo umount /mnt/dpos
   ```
3. Mount the disk again, read-only, and read the file back from the device:
   ```sh
   sudo mount -o ro /dev/sdX1 /mnt/dpos
   sha256sum /mnt/dpos/DPOSMCP.BIN
   sudo umount /mnt/dpos
   ```
   Check: the sha256 equals the one in step 1. A hash taken before the unmount is answered from the PC's memory and
   says nothing about the file on the device. If it differs, copy the file again; do not start the device with it.
4. Leave "USB connect" on the device screen, unplug the cable, and power off and on **without touching the screen**.
5. Expected: the stock screen appears first. After about 1.6 s stage 0 starts the loader, and the **loader menu**
   appears, with `Loader 3.0.0` in its top left corner ([../03-loader/menu.md](../03-loader/menu.md)).
   One touch on a tile starts it.

This way installs the loader only. Add Service with the installer ([../03-loader/service.md](../03-loader/service.md)),
or build the starter pack from this repository and copy it as in way A:

```sh
python3 tools/mk_starter_pack.py --out-dir /abs/folder
```

Expected: one line with the name, the size and the sha256 of the archive. The sha256 is the one the browser page
shows in its step 3. The tool refuses to build if a file differs from `release/SHA256SUMS`.

## If the menu does not appear

Stage 0 rejected the file (the device stays in the stock firmware) or the loader hangs.

1. Power off. Power on while touching the screen. You get the stock firmware.
2. Open **System → "USB connect"** and check the file: choose it under "Check a file" on the
   [browser page](https://mykobzar.github.io/dpos350p-mcp/), or take its sha256 and run `tools/mkplugin.py check`.
3. Copy a good file again, or delete `/DPOSMCP.BIN` to keep plain stock behaviour.

More ways back: [../01-overview/recovery.md](../01-overview/recovery.md).

## Next

- Use the loader: [../03-loader/README.md](../03-loader/README.md).
- Wi-Fi and apps with their own FPGA design need the ESP module: [../04-esp32/README.md](../04-esp32/README.md).
  Once the module is in your network, the loader is reachable over Wi-Fi as well.

Next: [5-uninstall.md](5-uninstall.md) (only if you want to go back)

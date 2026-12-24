# Install the loader

Copy the loader file to the device disk and start the device into the loader menu for the first time.

**Needs:** stage 0 on the device ([3-stage0.md](3-stage0.md)); battery at least 40 %.

> **Warning.** If the device does not show the loader menu afterwards, power on while touching the screen: you get the
> stock firmware, and you can fix or delete the file through "USB connect".

## 1. Check the loader file

Use the prebuilt loader 3.0.0, `release/loader/DPOSMCP.BIN`, or your own build
([../08-develop/loader-build.md](../08-develop/loader-build.md)).

```sh
python3 tools/mkplugin.py check release/loader/DPOSMCP.BIN
sha256sum release/loader/DPOSMCP.BIN
```

Expected: a line starting with `OK: release/loader/DPOSMCP.BIN payload 142816 bytes, load 0x43100000`, and the sha256
`9d3e69cb4d8d68831f856606855769fa3036b826f0d69cf3aefa5d41b546f2a8` (142 848 bytes, build string `mcpscope-ldr70`).
`check` repeats every condition stage 0 applies; a file that passes it is accepted by stage 0.

If the hash of your own build differs, your toolchain or sources differ. Do not install that file until you know why.

## 2. Copy it to the disk

1. Power on and open **System → "USB connect"**. Connect the cable and mount the disk:
   ```sh
   sudo mount -o rw,uid=$(id -u) /dev/sdX1 /mnt/dpos
   ```
2. Copy the loader to the root as `DPOSMCP.BIN` and read it back:
   ```sh
   cp release/loader/DPOSMCP.BIN /mnt/dpos/DPOSMCP.BIN
   sync && sha256sum /mnt/dpos/DPOSMCP.BIN && sudo umount /mnt/dpos
   ```
   Check: the sha256 read back equals the one in step 1.
3. Leave "USB connect" on the device screen, unplug the cable, and power off and on **without touching the screen**.
4. Expected: the stock screen appears first. After about 1.6 s stage 0 starts the loader, and the **loader menu**
   appears, with `Loader 3.0.0` in its top left corner ([../03-loader/menu.md](../03-loader/menu.md)).
   One touch on a tile starts it.

Status: copying a loader file through "USB connect" was done 6 times on the test unit with earlier loader files. The
files from 2.4.0 on reached the test unit through the loader's update command, so the direct copy of 3.0.0 was not
done 🟡. Stage 0 checks the file the same way in both cases.

## If the menu does not appear

Stage 0 rejected the file (the device stays in the stock firmware) or the loader hangs.

1. Power off. Power on while touching the screen. You get the stock firmware.
2. Open **System → "USB connect"** and check the file: its sha256 and `tools/mkplugin.py check`.
3. Copy a good file again, or delete `/DPOSMCP.BIN` to keep plain stock behaviour.

More ways back: [../01-overview/recovery.md](../01-overview/recovery.md).

## Next

- Use the loader: [../03-loader/README.md](../03-loader/README.md).
- Wi-Fi and apps with their own FPGA design need the ESP module: [../04-esp32/README.md](../04-esp32/README.md).
  Once the module is in your network, the loader is reachable over Wi-Fi as well.

Next: [5-uninstall.md](5-uninstall.md) (only if you want to go back)

# macOS: the install with the Finder and a browser

For an owner of a DPOS350P with a Mac: how to do the PC part of levels 1 and 2, and of the ways back, with the Finder
and a web browser. No Terminal and no program to install. The pages of the route say what each step changes on the
device and what the device shows; this page says how each PC action is done on macOS.

**Needs:** a Mac with a web browser; a USB-C **data** cable; the device with at least 40 % battery.

> **Warning.** Read [../01-overview/safety.md](../01-overview/safety.md) first. On the device disk, never erase or
> format, never run First Aid, and never open the `.iso` file: [the full list](#never-do-on-the-device-disk).

## The route

Do the steps in this order. Each row names the page that explains the step and the part of this page that shows the
PC actions.

| Step | What it is | On macOS |
|---|---|---|
| 1 | Back up the internal disk: [2-backup.md](2-backup.md#way-a-copy-the-files-with-a-file-manager) | [Show filename extensions](#show-filename-extensions), [Connect the device disk](#connect-the-device-disk), [Copy the whole disk to the Mac](#copy-the-whole-disk-to-the-mac) |
| 2 | Make the patched update file `DPOS350P-MCP.iso` with the browser page: [3-stage0.md](3-stage0.md#way-a-the-page-in-your-browser) | [Download the files](#download-the-files) |
| 3 | Flash it with the device's own updater: [3-stage0.md](3-stage0.md#2-flash-with-the-stock-updater) | [Put the update file on the disk](#put-the-update-file-on-the-disk) |
| 4 | Copy the starter pack, the loader and the app Service: [4-loader.md](4-loader.md#way-a-copy-the-starter-pack) | [Copy the starter pack](#copy-the-starter-pack) |
| 5 | In Service, save a backup of the firmware flash to the internal disk and copy it to the Mac: [../03-loader/service.md](../03-loader/service.md#back-up-the-flash-to-the-internal-disk) | [Copy the whole disk to the Mac](#copy-the-whole-disk-to-the-mac), for the folder `BACKUP` |
| back | Start the stock oscilloscope, remove the loader, put the original firmware back: [5-uninstall.md](5-uninstall.md) | [Ways back](#ways-back) |

## Show filename extensions

The Finder can hide the end of file names such as `.iso` and `.zip`. With the extensions hidden you cannot see whether
the update file has the right name.

In the Finder choose **Finder > Settings**, click **Advanced** and select **Show all filename extensions**.

Source: Apple,
[Show or hide filename extensions on Mac](https://support.apple.com/guide/mac-help/show-or-hide-filename-extensions-on-mac-mchlp2304/mac).

## Connect the device disk

1. Switch the device on. On its screen open **System → "USB connect"**.
2. Connect the cable to the Mac. A Mac laptop may ask whether the new accessory may connect: allow it, or the disk
   does not appear (Apple,
   [Allow USB and other accessories to connect to your Mac](https://support.apple.com/en-us/102282)).
3. Open a Finder window. The device disk is listed below **Locations** in the sidebar; it is about 120 MB in size.
   Click it.
4. If macOS says that it cannot read the disk and offers to initialize or erase it, do not agree: choose to eject or
   ignore, and do not go on with the install.

The disk stays on the Mac for as long as the device shows the "USB connect" screen. Do not leave that screen and do not
switch the device off while the Mac copies.

Source: Apple,
[Connect and use other storage devices with Mac](https://support.apple.com/guide/mac-help/connect-storage-devices-mac-mchl027f1d66/mac).

### The hidden files macOS adds

macOS may put hidden files and folders on the disk; all of their names start with a dot: `.DS_Store`,
`.Spotlight-V100`, `.Trashes`, `.fseventsd`, and next to a copied file a small second file such as
`._DPOS350P-MCP.iso` or `._DPOSMCP.BIN`. **Leave them where they are.** They do not disturb any step:

- the stock firmware and its updater skip every name that starts with a dot when they look for the update file. Such a
  file is neither taken as the update nor deleted, and it does not stop the update
  ([../09-reference/boot-and-flash.md](../09-reference/boot-and-flash.md#which-names-the-search-takes));
- stage 0 opens only the file `DPOSMCP.BIN`;
- the loader shows as apps only folders in `apps` whose names consist of the letters A–Z, digits and `_`, and reads
  only the files that an `APP.INF` names.

## Copy the whole disk to the Mac

1. Make a new, empty folder on the Mac, for example `DPOS350P-disk` in `Documents`.
2. Open the device disk in the Finder, click into the list of files, press **Command-A** to select everything, then
   **Command-C**.
3. Open the new folder and press **Command-V**. Wait until the copy is finished.
4. If the Finder says that an item could not be copied, the copy is not complete: delete the folder on the Mac and
   start again.
5. Check that the copy is complete. For every file and folder on the top level of the device disk, select it, choose
   **File > Get Info** (Command-I) and note its size in bytes. Do the same for the item of the same name in the folder
   on the Mac. Every pair must be equal, and no item of the disk may be missing in the folder.
6. Keep the folder on the Mac. Do not copy it back to the device disk.

Copy and never move: the files stay on the device.

The same steps copy one folder, such as `BACKUP` after a backup made in Service: select that folder only.

Source: Apple,
[Get file, folder, and disk information on Mac](https://support.apple.com/guide/mac-help/get-file-folder-and-disk-information-on-mac-mchlp1774/mac).

## Download the files

All of them come from the [browser page](https://mykobzar.github.io/dpos350p-mcp/); the browser saves them to the
folder `Downloads`.

| File | From | "Check a file" on the page answers |
|---|---|---|
| `DPOS350P-MCP.iso`, the patched update file | step 1 of the page | `This is the patched update file DPOS350P-MCP.iso (stock firmware of 2025-06-19 with stage 0).` |
| `dpos350p-starter-3.0.0.zip`, the starter pack | step 3 of the page | `This is the starter pack dpos350p-starter-3.0.0.zip (loader 3.0.0 and Service 1.0).` |
| `DPOS350P_Firmware_file.zip`, FNIRSI's archive with the original update file `DPOS350P-FNIRSI-2025619.iso` | the FNIRSI "Manuals & Firmwares" page for the DPOS350P ([1-pc-setup.md](1-pc-setup.md#5-the-official-update-file)) | for the `.iso` taken out of the archive: `This is the official FNIRSI update file DPOS350P-FNIRSI-2025619.iso (stock firmware of 2025-06-19).` |

- **Get the original update file before you flash anything, and keep it.** It is the way back to the original
  firmware. The button of the page uses FNIRSI's archive inside the browser tab and does not save it for you.
- If `Downloads` already holds a file with the same name, the browser saves the new one under another name, such as
  `DPOS350P-MCP (1).iso`. Delete the old copies first, or rename the new file to exactly `DPOS350P-MCP.iso`: select
  the file, press **Return**, type the name, press **Return** (Apple,
  [Rename files, folders, and disks on Mac](https://support.apple.com/guide/mac-help/rename-files-folders-and-disks-on-mac-mchlp1144/mac)).
- **Do not open the `.iso` file**, neither by a double click nor with any program. It is not a disk image for the
  Mac. It is only copied to the device. If macOS tried to open it, close the message and go on; the file itself is
  unchanged, which "Check a file" confirms.
- To unpack an archive, double-click the `.zip` file. The unpacked item appears in the same folder (Apple,
  [Zip and unzip files and folders on Mac](https://support.apple.com/guide/mac-help/zip-and-unzip-files-and-folders-on-mac-mchlp2528/mac)).
  If the browser has already unpacked the archive, `Downloads` holds the folder instead of the `.zip` file: use the
  folder.

## Put the update file on the disk

This is the PC part of flashing, for the patched file and, on the way back, for the original file. What the device
does with the file: [3-stage0.md](3-stage0.md#2-flash-with-the-stock-updater).

1. [Connect the device disk](#connect-the-device-disk). The battery must be at 40 % or more.
2. Look at the top level of the disk. If a file whose name ends in `.iso` is already there,
   [delete it](#delete-a-file-from-the-disk).
3. Copy the update file from `Downloads` to the **top level** of the disk, not into a folder: select the file, press
   **Command-C**, open the disk, press **Command-V**.
4. Check: exactly **one** file that you can see on the top level ends in `.iso`. Its name has one dot and a lower-case
   `iso`, and its size is 948,310 bytes (**File > Get Info**).
5. [Eject the disk](#eject-the-disk), then [check the file from the disk](#check-a-file-that-is-on-the-disk) and eject
   again.
6. Leave "USB connect" on the device screen, unplug the cable, switch the device off and on, and
   **wait until the oscilloscope screen is back**. Do not press the power button while the device writes.

## Copy the starter pack

The steps and what the device shows afterwards: [4-loader.md](4-loader.md#way-a-copy-the-starter-pack). On macOS:

1. Unpack the archive: double-click `dpos350p-starter-3.0.0.zip` in `Downloads`. The things to copy are inside the
   unpacked folder `dpos350p-starter-3.0.0`.
2. [Connect the device disk](#connect-the-device-disk).
3. If the disk has **no** folder `apps`: select `DPOSMCP.BIN` and the folder `apps` in the unpacked folder, press
   **Command-C**, open the top level of the disk and press **Command-V**.
4. If the disk **already has** a folder `apps`: copy `DPOSMCP.BIN` to the top level of the disk. Then open `apps` in
   the unpacked folder, copy the folder `SERVICE`, open `apps` on the disk and paste it there.
   **Do not copy the folder `apps` itself onto the disk in this case.** When a folder of the same name is already
   there, the Finder offers to **replace** it, and replacing removes everything the old folder held: the other apps
   and their calibration files. If that question appears for `apps`, choose **Stop**.
5. [Eject the disk](#eject-the-disk), then [check `DPOSMCP.BIN` from the disk](#check-a-file-that-is-on-the-disk).
   Expected: `This is release/loader/DPOSMCP.BIN.` Eject again.
6. Leave "USB connect" on the device screen, unplug the cable, and switch the device off and on **without touching
   the screen**.

Source for the folder question: Apple,
[Organize files in folders on Mac](https://support.apple.com/guide/mac-help/organize-files-with-folders-mh26885/mac).

## Eject the disk

macOS may still hold a part of a copied file in its memory after the copy has finished on the screen. Ejecting writes
all of it to the device.

1. In the Finder sidebar click the **Eject** button next to the name of the device disk, or select the disk and choose
   **File > Eject**.
2. Wait until the disk is gone from the sidebar. Only then unplug the cable.

If the disk cannot be ejected, an app is still using a file on it: close the browser tab in which you chose a file
from the disk and the Get Info windows, and try again.

Source: Apple,
[Connect and use other storage devices with Mac](https://support.apple.com/guide/mac-help/connect-storage-devices-mac-mchl027f1d66/mac).

## Check a file that is on the disk

A file checked right after the copy is answered from the Mac's memory and says nothing about the copy on the device.
So the disk is ejected and connected again first.

1. [Eject the disk](#eject-the-disk) and unplug the cable. The device keeps showing "USB connect".
2. Plug the cable in again. The disk comes back in the Finder sidebar.
3. On the [browser page](https://mykobzar.github.io/dpos350p-mcp/), under "Check a file", press the button for choosing
   a file and choose the file **on the device disk**, not the one in `Downloads`.
4. Compare the answer with the one in the [table above](#download-the-files); for `DPOSMCP.BIN` it is
   `This is release/loader/DPOSMCP.BIN.` After any other answer, delete the file on the disk and copy it again. Do not
   switch the device off and on with a file that did not pass.
5. [Eject the disk](#eject-the-disk) again.

## Delete a file from the disk

1. Select the file on the device disk and press **Command-Delete**. The file moves to the Trash and is gone from the
   top level of the disk.
2. To remove it for good, open the Trash while the disk is still connected, Control-click the file and choose
   **Delete Immediately**.
3. [Eject the disk](#eject-the-disk).

Source: Apple,
[Delete files and folders on Mac](https://support.apple.com/guide/mac-help/delete-files-and-folders-on-mac-mchlp1093/mac).

## Ways back

What each of them does, and what the device shows: [5-uninstall.md](5-uninstall.md) and
[../01-overview/recovery.md](../01-overview/recovery.md).

| You want | On the device | On the Mac |
|---|---|---|
| the stock oscilloscope, once | switch on **while touching the screen**; or touch "Standard" in the menu | nothing |
| to repair or remove the loader | switch on while touching the screen, then **System → "USB connect"** | open the disk; copy `DPOSMCP.BIN` (and, if you like, the folder `apps`) to the Mac; then copy a good `DPOSMCP.BIN` over it as in [Copy the starter pack](#copy-the-starter-pack), or [delete `DPOSMCP.BIN`](#delete-a-file-from-the-disk). [Eject the disk](#eject-the-disk). Switch the device off and on |
| the original firmware | switch on while touching the screen, then **System → "USB connect"**; battery at 40 % or more | [put the update file on the disk](#put-the-update-file-on-the-disk), this time your original `DPOS350P-FNIRSI-2025619.iso`, as the only `.iso` on the top level |
| to go on after an update that did not finish: the device shows no oscilloscope and appears on the Mac as a disk by itself | leave it on and connected | copy the original `DPOS350P-FNIRSI-2025619.iso` to the top level of that disk, [eject](#eject-the-disk), switch the device off and on |

## Never do on the device disk

| Never | Why |
|---|---|
| erase or format the disk, in Disk Utility or when macOS offers it | the device accepts only the file system it made itself. At the next update its updater formats a disk that was formatted on a PC, and every file on it is lost, the update file included ([../09-reference/boot-and-flash.md](../09-reference/boot-and-flash.md#how-the-stock-updater-works)) |
| run First Aid or any other repair on the disk | the device made this file system and reads it with its own code; a repair by the Mac changes it. If macOS reports a problem, copy your files to the Mac and leave the disk as it is |
| open, mount, burn or unpack the `.iso` | the device needs the file itself, byte for byte |
| keep two `.iso` files on the top level, or a half-finished download | the device takes the first one it finds and deletes a file that is not a valid update |
| let the Finder replace the folder `apps` when it already exists | it holds the other apps and their calibration files |
| rename, move or delete the device's own folders and files | they are the device's data and your captures |
| unplug the cable, leave "USB connect" or switch the device off before the disk is ejected | the last part of a file may not be on the device yet |
| keep the only copy of a backup on the device disk | if the disk is lost, so is the backup |

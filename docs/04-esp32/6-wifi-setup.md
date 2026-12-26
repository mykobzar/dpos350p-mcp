# How do I set the module up and put it on my Wi-Fi network?

This page covers the first setup of a module that has just got its firmware, how to reach the module afterwards, how
to change its network and passwords later, and what to do when the module password is forgotten. It is for the module
fitter.

**Needs:** the module with firmware 0.16.0 ([First firmware](5-firmware.md)); a phone or a PC with Wi-Fi.

## First setup

Do it on the bench, right after the firmware is written, with the board powered from the USB cable. A module that was
never set up raises its own Wi-Fi network for this and offers one page.

1. On a phone or a PC, open the list of Wi-Fi networks and join **`DPOS-SETUP-XXXX`** (XXXX: four characters of your
   module). The password is **`dpos-first-setup`**. It is the same for every module and serves only the setup.
2. Open **`http://192.168.4.1/`** in the browser of that phone or PC. Expected: the page "DPOS350P Wi-Fi module: first
   setup", with the firmware version and the name of the setup network under the title. While you are on this
   network, the phone or PC has no internet.
3. **1. Home Wi-Fi** (optional). The page lists the networks in reach. Touch yours and type its password; "Refresh"
   searches again; for a network with a hidden name choose "Other network: type its name". The first row, "Skip: no
   home Wi-Fi for now", is chosen at the start: with it the module is reached only through its own network, and the
   home network can be set later.
4. **2. Module password** (optional). Make up a new password. It is **not** the password of your home Wi-Fi: it
   protects the module's own Wi-Fi network `DPOS-ESP-XXXX` and its control page, and the PC programs use it. Wi-Fi
   itself needs at least 8 characters; at most 63; Latin letters, digits and symbols, no spaces. If you leave the
   field empty, the module's network is open and no login is asked: anyone on the same network can control the
   instrument, including switching it off and updating the module. Under "More options" you can give the network and
   the login two different passwords.
5. Press **Save and restart the module**. Expected: "Saved. The module is restarting." and the steps for your case:

   | You chose | The page tells you to |
   |---|---|
   | a home network | put the phone or PC back on your Wi-Fi network and open `http://dpos-esp-xxxx.local/` (xxxx: the same four characters, in lower case) |
   | "Skip" | join the Wi-Fi network `DPOS-ESP-XXXX` (with your password, or open) and open `http://192.168.4.1/` |

6. Log in with your module password (no login is asked if you set none). Expected: the page "DPOS350P service
   module" with the status table; the row "Network" shows your network and the module's address.

The setup network disappears a few seconds after the settings are saved.

Without the instrument the module stays awake for 10 minutes after it starts, and up to 30 minutes while a phone or
PC is on its setup network. If the network is gone, unplug the USB cable and plug it in again.

If something goes differently:

| What you see | What to do |
|---|---|
| `http://dpos-esp-xxxx.local/` does not open | look for the device `dpos-esp` in the list of devices of your router and open its address |
| the module did not join your network (wrong password, out of reach) | within about a minute it raises `DPOS-ESP-XXXX`. Join it, open `http://192.168.4.1/`, log in; the row "Network" says why; enter the network again |
| "No answer from the module" after pressing the button | look at the Wi-Fi list: `DPOS-SETUP-XXXX` still there — nothing was saved, join it and repeat; gone — the settings are saved, go on with step 5 |
| "Not saved: …" | the reason follows the colon; correct the field and press the button again |
| neither your network nor `DPOS-ESP-XXXX` shows the module after two minutes | unplug the module's power and plug it in again |

## How to reach the module afterwards

| Item | Value |
|---|---|
| Name on your network | `dpos-esp-xxxx.local` (this module's own name, mDNS); `dpos-esp.local` (the first module on the network; a second one becomes `dpos-esp-2.local`); `dpos-esp` (DHCP host name, shown by the router) |
| Own Wi-Fi network | `DPOS-ESP-XXXX` (the last two bytes of its MAC address), address `192.168.4.1`, channel 1, at most 2 clients |
| Security of the own network | WPA2 with your password, or open if you chose no password |
| Control page | `http://<name or address>/`: a login page with one field, the module password |
| PC programs | the same password ([HTTP API](http-api.md)) |

The module accepts a request only when it is addressed by one of these names or by its address. Under another name,
for example one your router made up, it answers `403`: use the address.

## How the module chooses a network

The logic is in [`mcpscope/esp/main/net_logic.c`](../../mcpscope/esp/main/net_logic.c) (checked by model tests):

- The module stores **one** network: your home network.
- After power-up it connects to the home network and stays there.
- If the home network is not set, the module raises **its own network** at once. If it is set but not seen for
  **30 s from start-up**, the module raises its own network then. If the network was there and drops later, it raises
  none: it waits for the network to come back. It does not restart for lack of a network.
- While its own network is up, the module keeps trying the home network. Once it is connected and its own network has
  had no clients for **60 s**, the own network is removed.
- Another network only **by command and without saving**: `POST /api/wifi/temp` (same body as `/api/wifi`); back with
  `POST /api/wifi/home`. After a restart or power-off the home network applies again.
- No network change while an update, a design load, a JTAG read or the "install in progress" flag is active: the answer
  is `409 busy`.

Bands: 5 GHz is tried first; after 25 s without a connection the module uses both bands. 802.11n HT40 is tried first;
802.11ax 20 MHz after 12 s without a connection.

## Change the home network later

On the module's page, section "Connect the module to your Wi-Fi network": press "Find networks", pick your network,
enter its password and press "Connect". "Forget network" under "More" removes the stored network; the module then
raises its own network.

The same with curl:

```sh
curl -u admin:<module password> -X POST -H 'Content-Type: application/json' \
     -d '{"ssid":"<network name>","pass":"<network password>"}' http://192.168.4.1/api/wifi
```

The network name must be 1–32 characters; the password empty or 8–64 printable characters. To forget the home network:
`POST /api/forget`.

## Change the module passwords later

On the module's page, section "Passwords": type a new login password or a new Wi-Fi password of the module's own
network, or tick the box that removes one, and press "Save". The change takes effect after the module restarts: press
"Restart" on the same page.

## Through the device USB and the loader

This path needs no Wi-Fi. It works for a module that has had its first setup. The device must be in the loader menu
and connected to the PC by USB ([The PC tool](../03-loader/pc-tool.md)). Run the commands from the repository root.

> **Warning.** The device has one USB port: it either charges or carries data. Keep the battery at 40 % or more for
> changes; reconnect the charger when you are done.

1. Read the module state (read only):
   ```sh
   .venv/bin/python -m mcpscope.tools.l2.esp_ctl state
   ```
   Expected: version, CRC-32, idle state, outputs `0x0`, key not pressed, network state.
2. See what a change would do, without doing it:
   ```sh
   .venv/bin/python -m mcpscope.tools.l2.esp_ctl net-set --ssid <network name> --pass-file /abs/wifi-pass.txt \
           --rollback-dir /abs/rollback
   ```
   Expected: the PC-side checks and the list of actions; the device is not accessed.
3. Set the home network:
   ```sh
   DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.l2.esp_ctl net-set --ssid <network name> \
           --pass-file /abs/wifi-pass.txt --rollback-dir /abs/rollback --go
   ```
4. Set a new password of the module's own network the same way (8 to 63 characters):
   ```sh
   DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.l2.esp_ctl ap-pass --pass-file /abs/ap-pass.txt \
           --rollback-dir /abs/rollback --go
   ```
   To forget the home network: `esp_ctl net-forget --rollback-dir /abs/rollback --go`.
5. Check with `esp_ctl state` again.

Passwords are never accepted on the command line (they would be visible in the process list): they come from a file
(`--pass-file`) or are typed when asked. Without `--go` and `DPOS_ROLLOUT_OK=1` the tool only prints what it would do.

Exit codes of `esp_ctl`: 0 done; 1 refused, nothing changed; 2 command sent but the outcome is not verified (read
`state`); 4 not started.

## The module password is forgotten

The password cannot be read back, and it cannot be reset over the network. There are two ways back; the first one
needs no opening of the case.

### Reset the module from the PC over the device's USB

The shortest way. It needs loader 3.1.0 ([update the loader](../03-loader/update.md#from-300-to-310)), module firmware
0.16.0, the device in the loader menu and connected to the PC by USB ([The PC tool](../03-loader/pc-tool.md)), the
battery at 40 % or more, and a person at the device. Run from the repository root.

1. See what would be done; the device is not accessed:
   ```sh
   .venv/bin/python -m mcpscope.tools.l2.esp_ctl factory-reset --rollback-dir /abs/rollback
   ```
2. Ask for the reset:
   ```sh
   DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.l2.esp_ctl factory-reset --rollback-dir /abs/rollback --go
   ```
3. **On the device** the question `Reset the module?` appears. Hold the right key, **`Reset: hold 2 s`**. `Cancel`,
   the left key, leaves everything as it is; so does no answer before the count on the screen runs out.

   ![The question "Reset the module?" on the device screen, with the keys Cancel and "Reset: hold 2 s"](../../images/loader-module-reset.png)

4. Restart the module:
   ```sh
   DPOS_ROLLOUT_OK=1 .venv/bin/python -m mcpscope.tools.l2.esp_ctl restart --rollback-dir /abs/rollback --go
   ```
5. The module has forgotten the home network and both passwords and raises `DPOS-SETUP-XXXX` again. Do the
   [first setup](#first-setup) from a phone.

The reset works only over the device's USB, never over Wi-Fi: who can reset the module has the device in his hands.
The firmware of the module is not touched.

To keep the home network and only set a new module password, use `admin-pass` in place of `factory-reset` in step 2
(no question on the screen), with the new password in a file (`--pass-file /abs/new-pass.txt`) or typed twice when
asked; then restart the module as in step 4.

### Erase the module over its own USB

For a module that is still on the bench, or when the way above is not available.

1. Connect the XIAO's USB port to a PC and open the [browser page](https://mykobzar.github.io/dpos350p-mcp/esp/). On a
   module that is fitted, that port is inside the case: read [Opening the device safely](2-opening-and-safety.md)
   before you open it.
2. Open "Forgot the module password: erase everything", tick **Erase everything before the write** and press the
   button, which now reads **Choose the port, erase everything and write**. This erases the stored Wi-Fi network and
   both passwords and writes the firmware again. With esptool: the two commands of
   [First firmware, way B](5-firmware.md#way-b-one-esptool-command), `erase-flash` first.
3. Do the [first setup](#first-setup) again.

Nothing about the device is lost either way: the module stores no designs and no calibration.

Next: [Update the module firmware](7-update.md)

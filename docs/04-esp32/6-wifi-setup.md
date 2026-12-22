# How do I put the module on my Wi-Fi network?

This page explains how the module chooses a network, its own setup access point, and two ways to give it your home
network: through the access point, or through the device's USB and the loader. It is for the module fitter.

**Needs:** the module flashed ([Build and first flash](5-firmware.md)); the passwords you set in `secrets.h`.

## How the module chooses a network

The logic is in [`mcpscope/esp/main/net_logic.c`](../../mcpscope/esp/main/net_logic.c) (checked by model tests):

- The module stores **one** network: your home network.
- After power-up it connects to the home network and stays there.
- If the home network is not set, or not seen for **30 s from start-up**, the module raises **its own access point**
  for setup. If the network was there and drops later, it raises **no** access point: it waits for the network to come
  back. It does not restart for lack of a network.
- While the access point is up the module keeps trying the home network. Once it is connected and the access point has
  had no clients for **60 s**, the access point is removed.
- Another network only **by command and without saving**: `POST /api/wifi/temp` (same body as `/api/wifi`); back with
  `POST /api/wifi/home`. After a restart or power-off the home network applies again.
- The access point is **never open**: always WPA2 with a password. If the driver does not confirm the settings, the
  access point is not raised at all.
- No network change while an update, a design load, a JTAG read or the "install in progress" flag is active: the answer
  is `409 busy`.

Bands: 5 GHz is tried first; after 25 s without a connection the module uses both bands. 802.11n HT40 is tried first;
802.11ax 20 MHz after 12 s without a connection.

## The module's access point and names

| Item | Value |
|---|---|
| Access point name | `DPOS-ESP-XXXX` (the last two bytes of its MAC address) |
| Address | `192.168.4.1` |
| Channel, clients | channel 1, at most 2 clients |
| Security | WPA2, password `SECRET_AP_PASS` (or the one set later) |
| Name on your network | `dpos-esp` (DHCP host name) and `dpos-esp.local` (mDNS) |

🟡 Firmware 0.15.0 has never raised its access point on the test unit (it always found its home network).

## Path A: through the access point (phone or laptop) 🟡

1. Power the module with no home network configured (a fresh flash). Expected: after 30 s the network `DPOS-ESP-XXXX`
   appears.
2. Join it with the password `SECRET_AP_PASS`.
3. Open `http://192.168.4.1/`, log in as `SECRET_ADMIN_USER` / `SECRET_ADMIN_PASS`, scan, pick your network, enter its
   password and save. Or with curl:
   ```sh
   curl -u admin:<admin password> -X POST -H 'Content-Type: application/json' \
        -d '{"ssid":"<network name>","pass":"<network password>"}' http://192.168.4.1/api/wifi
   ```
   The network name must be 1–32 characters; the password empty or 8–64 printable characters.
4. Expected: the module joins your network; the access point goes away 60 s later if nobody is connected to it.
5. Check: `curl -u admin:<admin password> http://dpos-esp/api/status` returns JSON with the network state.

To forget the home network (the access point comes back): `POST /api/forget`.

## Path B: through the device USB and the loader

This path needs no Wi-Fi. The device must be in the loader menu and connected to the PC by USB
([The PC tool](../03-loader/pc-tool.md)). Run the commands from the repository root.

> **Warning.** The device has one USB port: it either charges or carries data. Keep the battery at 40 % or more for
> changes; reconnect the charger when you are done.

1. Read the module state (read only):
   ```sh
   python3 -m mcpscope.tools.l2.esp_ctl state
   ```
   Expected: version, CRC-32, idle state, outputs `0x0`, key not pressed, network state.
2. See what a change would do, without doing it:
   ```sh
   python3 -m mcpscope.tools.l2.esp_ctl net-set --ssid <network name> --pass-file /abs/wifi-pass.txt \
           --rollback-dir /abs/rollback
   ```
   Expected: the PC-side checks and the list of actions; the device is not accessed.
3. Set the home network:
   ```sh
   DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.l2.esp_ctl net-set --ssid <network name> \
           --pass-file /abs/wifi-pass.txt --rollback-dir /abs/rollback --go
   ```
4. Set a new access-point password the same way:
   ```sh
   DPOS_ROLLOUT_OK=1 python3 -m mcpscope.tools.l2.esp_ctl ap-pass --pass-file /abs/ap-pass.txt \
           --rollback-dir /abs/rollback --go
   ```
   To forget the home network: `esp_ctl net-forget --rollback-dir /abs/rollback --go`.
5. Check with `esp_ctl state` again.

Passwords are never accepted on the command line (they would be visible in the process list): they come from a file
(`--pass-file`) or are typed when asked. Without `--go` and `DPOS_ROLLOUT_OK=1` the tool only prints what it would do.

Exit codes of `esp_ctl`: 0 done; 1 refused, nothing changed; 2 command sent but the outcome is not verified (read
`state`); 4 not started.

| What | Verified |
|---|---|
| `esp_ctl state` | ✅ on the test unit |
| `esp_ctl net-set`, `ap-pass` | 🟡 tested on the PC against the real loader and module code, not on the device |

Next: [Update the module firmware](7-update.md)

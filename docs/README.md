# Documentation map

For every reader: which pages to read, in which order, for what you want to do. New here with a device in your hands:
start with [get-started.md](get-started.md), which says what you need and takes you through the install level by level.
Start with [01-overview](01-overview/README.md) if you do not know the project yet. Confidence marks (✅ 🟡 ❓) are
explained in the [root README](../README.md#confidence-marks).

## Reading routes

### Device user: install the loader, use it, go back to stock

First [get-started.md](get-started.md): what you need and the four levels of the install. Then:

1. [01-overview/architecture.md](01-overview/architecture.md) — the parts and what they change in your device.
2. [01-overview/safety.md](01-overview/safety.md) — what never to do, battery rules, backups.
3. [02-install/README.md](02-install/README.md) — the install route and the checklist, then its five pages in order.
   Without the command line: [02-install/windows.md](02-install/windows.md), [02-install/macos.md](02-install/macos.md).
4. [03-loader/README.md](03-loader/README.md) — the menu, "Standard", apps, the PC tool, loader updates.
5. [03-loader/patched-firmware.md](03-loader/patched-firmware.md) — start patched builds of the factory firmware from
   the menu (no ESP module needed); [03-loader/own-patched-build.md](03-loader/own-patched-build.md) for your own build.
6. [03-loader/service.md](03-loader/service.md) — check the device, back up its flash, restore its calibration (no ESP
   module needed).
7. [01-overview/recovery.md](01-overview/recovery.md) — every way back, from easiest to hardest.

### Module fitter: add the ESP module

1. [01-overview/safety.md](01-overview/safety.md) and [09-reference/hardware.md](09-reference/hardware.md).
2. [04-esp32/README.md](04-esp32/README.md), then its pages 1 to 9 in order.
3. [03-loader/apps.md](03-loader/apps.md) — install the apps that need the module.

### MCP / AI user: capture data from a PC or an AI agent

1. [05-scope/README.md](05-scope/README.md) — what the scope app does, quick start.
2. [06-mcp/README.md](06-mcp/README.md), [06-mcp/install.md](06-mcp/install.md), [06-mcp/tools.md](06-mcp/tools.md).
3. [05-scope/calibration.md](05-scope/calibration.md) and [05-scope/performance.md](05-scope/performance.md).

### Developer: write an app or an FPGA design

1. [01-overview/architecture.md](01-overview/architecture.md) and [08-develop/README.md](08-develop/README.md).
2. [08-develop/device-rules.md](08-develop/device-rules.md) — the rules every build must keep.
3. [08-develop/app-folder.md](08-develop/app-folder.md), [app-runtime.md](08-develop/app-runtime.md),
   [core-library.md](08-develop/core-library.md), [app-build-and-check.md](08-develop/app-build-and-check.md),
   [example-app.md](08-develop/example-app.md).
4. FPGA: [08-develop/fpga-fast.md](08-develop/fpga-fast.md),
   [fpga-build-and-check.md](08-develop/fpga-build-and-check.md).
5. [08-develop/protocol.md](08-develop/protocol.md), [08-develop/tests.md](08-develop/tests.md),
   [08-develop/loader-build.md](08-develop/loader-build.md).
6. [09-reference](09-reference/README.md) — hardware, boot chain and flash, disk and memory maps.

### Listener: use the device as an FM / DAB+ radio

1. [02-install/README.md](02-install/README.md) and [04-esp32/README.md](04-esp32/README.md) — RADIO needs the loader and
   the ESP module.
2. [07-radio/README.md](07-radio/README.md), then [hardware-setup.md](07-radio/hardware-setup.md) and
   [install-and-use.md](07-radio/install-and-use.md).

## Folders

| Folder | What it answers |
|---|---|
| [01-overview](01-overview/README.md) | what the stack is, its status, safety, the ways back, the glossary |
| [02-install](02-install/README.md) | how to install stage 0 and the loader, and how to remove them |
| [03-loader](03-loader/README.md) | how to use the loader: menu, PC tool, apps, Service, patched firmware variants, updates |
| [04-esp32](04-esp32/README.md) | how to fit, flash, set up and check the ESP module |
| [05-scope](05-scope/README.md) | what the scope app does, its calibration and measured performance |
| [06-mcp](06-mcp/README.md) | how to connect a PC program or an AI agent |
| [07-radio](07-radio/README.md) | the FM/RDS and DAB+ receiver app |
| [08-develop](08-develop/README.md) | how to build and check apps, FPGA designs and the loader |
| [09-reference](09-reference/README.md) | hardware, boot chain and SPI NOR, disk and memory maps |
| [10-legacy](10-legacy/README.md) | the plugin line, its old launcher (archived) and its MCP server |

Every folder has a `README.md` as its entry page, with its own page list. A term you do not know:
[01-overview/glossary.md](01-overview/glossary.md).

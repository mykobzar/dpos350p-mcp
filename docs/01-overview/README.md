# Overview

For every reader, before anything else: what the stack is, what works today, what never to do, and how to get back when
something goes wrong. The project's goal is a universal instrument: functions load as separate apps from a menu, an app
may bring its own FPGA design, the stock oscilloscope stays untouched as "Standard", and the device is controlled over
Wi-Fi or USB from a PC and, through MCP, by AI agents.

Everything was verified on one unit, the test unit. Confidence marks (✅ 🟡 ❓) are explained in the
[root README](../../README.md#confidence-marks).

## Pages

Read them in this order.

| Page | What it answers |
|---|---|
| [architecture.md](architecture.md) | which parts the stack has, how they serve the goal, what needs the ESP module |
| [status.md](status.md) | what works, what works partly and what is not there, with the measured numbers |
| [safety.md](safety.md) | what never to do, the battery rules, the backups to make first, the risks that remain |
| [recovery.md](recovery.md) | every way back, from the easiest to the hardest |
| [glossary.md](glossary.md) | the terms used in this documentation |

Next: [architecture.md](architecture.md). The routes for each reader: [documentation map](../README.md).

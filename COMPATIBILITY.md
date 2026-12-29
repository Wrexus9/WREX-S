# WREX-S compatibility

Status as of December 29, 2026. This page covers WREX-S testing. A bundled OrcaSlicer printer profile can be used for slicing even when the corresponding WREX-S LAN controls still need hardware testing.

## Desktop

| Platform | Validation |
| --- | --- |
| Windows x64 | Offline slicing and export verified. Build 15 has physical printer validation with the optional WREX-C companion. Build 16 passed Windows CI and is awaiting hands-on acceptance. |
| macOS and Linux | WREX-S-specific builds and companion integration are pending validation. |

## Stock printer workflows

| Printer | Firmware evidence | Observed in testing | Remaining work |
| --- | --- | --- | --- |
| Flashforge Creator 5 Pro | Stock firmware. Version 2.0.0 was recorded in the earlier Build 11 test plan. The exact firmware version for the Build 15 session was unrecorded. | Build 15 with WREX-C 0.2.45. LAN review, camera preview and restart, transfer, explicit start, pause, resume, completion review and disconnect were tested with a three-color print. | Broader firmware coverage and hands-on acceptance of newer builds. |
| Creality K1 Max | Stock LAN testing. Exact firmware for the cited session was unrecorded. | Development testing recorded acknowledged transfer, start and pause operations. | Resume remains unresolved. Cancel and end-to-end outcome and recovery coverage remain pending. |
| Other printers | Pending | Upstream OrcaSlicer profiles may be available for slicing. | WREX-S LAN control and camera support need model-specific testing. |

## Current workflow

- Slicing and export run locally. Live monitoring and control use the optional WREX-C companion and a LAN connection to the printer.
- The validated Creator 5 Pro workflow uses an exported sliced file selected in the local monitor, followed by separate transfer and start confirmations. Direct **Send to Print** from a sliced plate is on the [roadmap](ROADMAP.md).
- The tested completion view reports estimated material use. Inventory reconciliation is in development.

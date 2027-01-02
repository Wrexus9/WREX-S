# WREX-S

WREX-S is a desktop 3D-printing slicer based on OrcaSlicer. It brings local slicing and printer control together, with plans to manage print queues, filament and a fleet from the same app. The goal is for the day-to-day workflow to feel familiar on supported printers running factory firmware. Slicing and file export work offline without a vendor account or a WREX account.

## Message from the Developer

I want to sit down, slice a plate, pick a printer and hit **Send to Print**. I should be able to do that without saving a sliced 3MF, opening another app, and picking the same file all over again. I also want to be able to use the printers I already own with their factory firmware and keep the parts of the manufacturer’s workflow that work well.

If I’m running one printer, it should feel like any other slicer. If I’m running several, I want to see what’s printing, what’s queued and how much filament I have left, all in the same place. I’d like those tools to be there when I need them and stay out of the way when I don’t.

— Wrexus9

## Development build notice

WREX-S is in active development. Use development builds at your own risk. Back up your profiles and projects before testing. Review sliced output and printer settings before starting a job, follow the printer manufacturer’s safety instructions, and supervise test prints.

WREX-S is provided “as is” under the [GNU Affero General Public License, version 3](LICENSE.txt). See sections 15 and 16 for the warranty disclaimer and limitation of liability.

## Current development builds

WREX-S is in development and the first public release is pending. The Windows x64 builds referenced below are developer builds. Public releases will appear on [GitHub Releases](https://github.com/Wrexus9/WREX-S/releases).

| Area | Current status |
| --- | --- |
| Slicing and presets | OrcaSlicer-based local slicing and export. The Windows developer baseline also passed an offline command-line slicing test. WREX-S has its own settings and data directories so it can run alongside OrcaSlicer. |
| Local printer workflow | The optional WREX-C local monitor supports a reviewed transfer and start workflow. On the stock Flashforge Creator 5 Pro, Build 15 was physically tested with a three-color print, including camera preview, transfer, start, pause, resume and completion review. |
| Profile review | Build 16 adds offline review of machine, process and filament profiles before applying changes. The Windows CI build passed and hands-on acceptance is pending. |
| Sending directly from the slicer | A **Send to Print** action for a sliced plate is planned. The current validated workflow uses the local monitor and a separately selected sliced file. |

See the [compatibility matrix](COMPATIBILITY.md) for printer-specific results, the [changelog](CHANGELOG.md) for developer builds and the [public roadmap](ROADMAP.md) for what’s next. The Windows integration is developed on the [WREX-S development branch](https://github.com/Wrexus9/WREX-S/tree/wrex/e4-1-native-monitor).

## OrcaSlicer credits and license

WREX-S is a fork of [OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer), initially based on OrcaSlicer 2.5.4. Thanks to SoftFever and the OrcaSlicer contributors, and to the Slic3r, PrusaSlicer, Bambu Studio, SuperSlicer and Cura communities whose work helped shape OrcaSlicer.

The [original README in this repository](https://github.com/Wrexus9/WREX-S/blob/0d129675a7590503c5fbe86e337d019ade0d7d24/README.md) preserves upstream credits and documentation. For slicer settings, calibration and upstream build instructions, see the [OrcaSlicer wiki](https://www.orcaslicer.com/wiki). WREX-S retains the [GNU Affero General Public License, version 3](LICENSE.txt).

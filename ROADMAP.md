# WREX-S public roadmap

WREX-S is being built around a familiar slice-to-print workflow on factory firmware where the printer’s local interface allows it. Local printing should work without a cloud account. Fleet, inventory and hosted features should be available when you need them.

## Validated

- Offline slicing and export from the Windows developer build.
- Supervised LAN printing and camera preview on the stock Flashforge Creator 5 Pro, including transfer, start, pause, resume and completion review. See the [compatibility matrix](COMPATIBILITY.md) for the tested scope.

## In development

- Continue testing stock-firmware workflows printer by printer, including Creality K1 Max resume and recovery.
- Finish testing offline profile review. Give users a clear choice about applying printer, filament and process settings from a 3MF while keeping their saved presets available.
- Prototype a standalone local plate queue, printer assignment and filament tracking, including review of estimated usage after a print.

## Planned

- Add **Send to Print** to the slicer so you can send the sliced plate to a supported printer without exporting and reopening it in the local monitor. Keep printer, plate and material selection visible before starting.
- Bring WREX-C connectivity into WREX-S so you can monitor and control printers from the same app. Extend the local workflow with print farm management, spool inventory, fleet and maintenance records.
- Add optional WREX account and Store access for order history and print requests through the existing WREX service.

## Experimental

- Explore non-planar slicing. It is a research topic and has no scheduled release.

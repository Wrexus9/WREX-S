# WREX-S changelog

This log covers WREX-S developer builds. For inherited slicer changes, see the [OrcaSlicer release notes](https://github.com/OrcaSlicer/OrcaSlicer/releases).

## Build 16 · December 29, 2026

- Added an optional offline profile review tool for comparing machine, process and filament profiles and inspecting project slot mapping.
- Windows x64 CI passed. Hands-on acceptance is pending. [Build 16 run](https://github.com/Wrexus9/WREX-S/actions/runs/52515091780)

## Build 15 · December 28, 2026

- Added an opt-in Creator 5 Pro workflow that lets the camera preview run alongside printer controls.
- On a stock Creator 5 Pro with WREX-C 0.2.45, a three-color print passed the reviewed transfer, start, pause, resume and completion checks. Camera preview, stopping and restarting the preview, and disconnecting were also tested. This is the latest build with confirmed printer testing. [Build 15 run](https://github.com/Wrexus9/WREX-S/actions/runs/52327489524)

## Builds 11–14 · December 27–28, 2026

| Build | Change |
| --- | --- |
| [14](https://github.com/Wrexus9/WREX-S/actions/runs/52317945057) | Added a separate Creator 5 Pro camera preview through WREX-C. |
| [13](https://github.com/Wrexus9/WREX-S/actions/runs/52306958323) | Added reuse of saved LAN connections for supervised controls and recovery review. |
| [12](https://github.com/Wrexus9/WREX-S/actions/runs/52285295030) | Added optional encrypted storage for LAN monitoring profiles on Windows. |
| [11](https://github.com/Wrexus9/WREX-S/actions/runs/52212040148) | Added a recovery-only view to inspect unresolved printer operations. |

## Builds 6–10 · December 26–27, 2026

- Introduced the optional WREX-C LAN monitor in the Windows app. Subsequent builds added transfer review, a separately confirmed start, active print controls, and review of completion and estimated material use. [Build 6 run](https://github.com/Wrexus9/WREX-S/actions/runs/52042580130) · [Build 10 run](https://github.com/Wrexus9/WREX-S/actions/runs/52202692795)

## Windows developer baseline · December 26, 2026

- Established a Windows x64 developer build from OrcaSlicer 2.5.4 and verified offline slicing from the packaged command-line tool. Later baseline work made cloud providers opt-in and isolated WREX-S settings from upstream OrcaSlicer. [Offline slicing CI run](https://github.com/Wrexus9/WREX-S/actions/runs/51975543529)

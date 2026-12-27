# WREX coin automated slicing regression preparation

2026-12-26. Source-only branch based on the corrected E3 revision c2bf76c.
The 3-color **Wrex coin 3.3mf** is the intended reference. The user has
uploaded that project, but the working environment failed to start;
no bytes, SHA-256, geometry, embedded presets or export from that file
could be inspected. Do not substitute an older same-name coin or commit
unreviewed user assets. coin-baseline.pending.json is explicitly not
approved and contains no input hash. Prior preview (historical, rounded):
three PETG tools black/white/red; fourth blue slot unused; total 2.88 g
(2.44 / 0.30 / 0.14), model 1.77 g, tower 1.11 g, 8m03s. Previous
C5P validation showed 270 C first-layer T0, 260 C subsequent T0/1/2,
70 C bed and textured PEI. These are proposed starting expectations,
not claimed to be the new project's exact settings or measurements.
Time is recorded, not a pass/fail gate. Tolerances are drafts for review,
never automatic golden-baseline changes.

## What the new harness does

Read-only, bounded ZIP/member/CRC processing of an explicitly selected
one-plate exported 3MF; never extracts paths. It reads format evidence
matching the current fork's implementation:
- Metadata/project_settings.config — effective protected machine,
  process, filament and bed settings; check configured slot colors and
  materials, tower enable flag and dedicated-nozzle mode.
- Metadata/slice_info.config — actual plate index/outside flag, one-based
  filament ID, used_g, color, type, weight, warning messages.
  Source: src/libslic3r/Format/bbs_3mf.cpp.
- Metadata/plate_N.gcode — independent per-tool rounded filament weight
  and non-Bambu total footer (src/libslic3r/GCode.cpp), active Tn tool,
  explicit M104/M109 and M140/M190 target commands, relative or explicitly
  reset absolute extrusion and positive XY moves tagged with
  FEATURE/TYPE: Prime tower and recognized model roles.
  Role strings: src/libslic3r/ExtrusionEntity.cpp, processor reserved tags
  in src/libslic3r/GCode/GCodeProcessor.cpp. No G-code execution.
- Metadata/plate_N.statistics.json — v1 stats (g, mm, mm3, s),
  summary.weight, filaments[].id, weight, model.weight,
  prime_tower.weight and summary.features["Prime tower"].
  Source: src/libslic3r/GCode/GCodeStatistics.cpp, bbs_3mf.hpp.
  --export-statistics is required: no fallback to guessing from comments.

Compare all available weights at explicit rounding tolerances. Require
three expected tools in metadata, statistics, footer and actual model
and prime tower deposition. Prove tower is not just a flag or travel.
Fail if fourth tool deposits model/tower or its used mass is positive.
Require commanded nozzle/bed targets at modeled first/later extrusion;
do not interpret firmware macros, vendor-specific indirect heater or
tool commands, or actual physical temperatures. The known coin fixture
expects linear moves (arc fitting disabled); unreviewed role/mapping,
ambiguous E mode or missing temperature evidence blocks the assertion.
This is narrow evidence, not comprehensive G-code parsing, collision,
firmware, geometry, print-quality or hardware safety validation. Unknown
custom macros, purge, retraction, offsets, tool motion and physical
temperature need existing C4/C5 review and supervised validation;
do not dispatch automatically. Source identity is verified by the local
runner; artifact-only checking cannot prove which model was sliced.

## Repeatable local workflow after baseline approval

1. Inspect and fingerprint the uploaded original project; confirm exact
   machine/process/filament IDs, temps/bed, tool mapping and intended
   colors. Obtain a **fresh known-good export with --export-statistics**
   from a known-good WREX-S candidate. Inspect prime tower in GUI, validate
   source/settings/metadata against actual G-code, then explicitly approve
   the baseline input hash and numeric tolerances. No real model or
   private profile is checked in at this stage.
2. Use the existing Windows portable candidate; no compile required.
   Copy the reviewed baseline to a separate JSON file and set approved
   only after review. Pin complete expected settings. The runner uses
   the approved project's embedded settings and refuses another source;
   if inherited profiles cause CLI failure, stop and review (no fallback).
3. In an offline test context with no accounts or printers, run:
   
       python run_coin.py --exe "C:\\path\\orca-slicer.exe" --model "C:\\path\\Wrex coin 3.3mf" --baseline coin-baseline.approved.json --work coin-regression-run

   A fresh directory contains staged input, independent data directory,
   output/regression.3mf, local slice.log and report.json. The runner
   invokes existing CLI with --datadir, --slice 0, --outputdir,
   --export-statistics and --export-3mf; checks return code and exact
   one-plate artifact, tracks source/exe/baseline/output SHA-256s. It
   does not start, transfer or contact a printer. Do not upload log or
   artifact automatically. The engine itself is not network-sandboxed;
   do the initial test offline. Use a disposable root, not stock data.
4. Validate an existing reviewed artifact without rerunning the slicer:

       python check_slice.py path/to/export.3mf coin-baseline.approved.json

5. Re-run this against each candidate or upstream update. Keep negative
   synthetic cases (tower disabled, flag on but no actual tower, travel/
   retract mistaken for extrusion, altered protected presets, wrong color,
   fourth tool, changed temps, metadata mismatch, warnings). An actual
   foreign-project import guard is future native work; comparing effective
   pinned settings is only the regression assertion boundary. No auto
   update of expected values based on a failing new output.

## Lightweight CI

Run from repository root:
    python3 -m unittest discover -s docs/wrex/reference/slicing-regression -v

Twenty synthetic fixture tests construct small nonprintable ZIP exports
with artificial G-code text and run the real checker. Branch-only Linux
workflow executes them without any slicer compilation or artifact download.
The local runner's unpinned-source refusal is tested without executing
a slicer. Real coin, CLI execution, Windows parsing, physical verification
and native integration are pending. Once the environment is available,
compare against the existing WREX-C C4/C5 validators and reuse them
rather than enabling parallel production validation logic.

"""Use an already-built WREX-S executable to slice one approved local coin.
Opt-in offline use only: no printer commands, no upload, no new build.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

from check_slice import check_archive, json_bytes, need, RegressionError, MAX_ARCHIVE


def run(exe, model, baseline_path, work):
    exe = exe.resolve(strict=True)
    model = model.resolve(strict=True)
    baseline_path = baseline_path.resolve(strict=True)
    baseline = json_bytes(baseline_path.read_bytes())
    need(exe.is_file() and model.is_file() and model.suffix.lower()==".3mf","Select executable and approved 3MF project")
    need(baseline.get("approved") is True,"Baseline pending review")
    need(model.stat().st_size<=MAX_ARCHIVE,"Source project exceeds fixture limit")
    need(hashlib.sha256(model.read_bytes()).hexdigest()==baseline.get("input_sha256"),"Source project SHA-256 mismatch")
    # User selects nonexistent output directory; no stock Orca directory reuse.
    # Real Windows E3 path/reparse guards also apply to the actual slicer root.
    work = work.absolute()
    need(not work.exists(),"Select a fresh regression work directory")
    work.mkdir(parents=False,exist_ok=False)
    data = work/"data"; data.mkdir()
    out = work/"output"; out.mkdir()
    project=work/"source.3mf";shutil.copyfile(model,project)
    need(hashlib.sha256(project.read_bytes()).hexdigest()==baseline["input_sha256"],"Staged source SHA-256 mismatch")
    # Use the fully reviewed embedded project settings, including filament
    # mapping. No fallback to another machine, default preset or profile.
    args=[str(exe),"--datadir",str(data),"--outputdir",str(out),"--slice","0",
          "--export-statistics","--export-3mf","regression.3mf",str(project)]
    with (work/"slice.log").open("wb") as log:
        result=subprocess.run(args,cwd=exe.parent,stdout=log,stderr=subprocess.STDOUT,timeout=480)
    need(result.returncode==0,"Slicer failed; review local slice.log")
    artifact=out/"regression.3mf"
    need(artifact.is_file(),"Expected regression.3mf not produced")
    report=check_archive(artifact,baseline)
    report["input_sha256"]=baseline["input_sha256"]
    with exe.open("rb") as stream:
        report["executable_sha256"]=hashlib.file_digest(stream,"sha256").hexdigest()
    report["baseline_sha256"]=hashlib.sha256(baseline_path.read_bytes()).hexdigest()
    (work/"report.json").write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")
    return report


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for arg in ("exe","model","baseline","work"):p.add_argument("--"+arg,type=Path,required=True)
    a=p.parse_args()
    try:print(json.dumps(run(a.exe,a.model,a.baseline,a.work),indent=2))
    except (RegressionError, OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as exc:
        print("REGRESSION RUN FAILED: "+str(exc))
        return 1
    return 0


if __name__=="__main__":
    raise SystemExit(main())

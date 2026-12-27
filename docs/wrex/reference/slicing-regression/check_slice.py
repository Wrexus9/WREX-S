"""Read-only, narrow regression checker for a reviewed dedicated-nozzle Orca export.
Not a physical print authorization, G-code interpreter, upload client or slicer.
"""
import argparse
from decimal import Decimal, InvalidOperation
import hashlib
import json
from pathlib import Path
import re
import xml.etree.ElementTree as ET
import zipfile

MAX_MEMBER = 64 * 1024 * 1024
MAX_ARCHIVE = 128 * 1024 * 1024
MODEL_ROLES = {"Inner wall","Outer wall","Overhang wall","Sparse infill","Internal solid infill",
               "Top surface","Bottom surface","Ironing","Bridge","Internal Bridge","Gap infill"}
OTHER_ROLES = {"Custom","Skirt","Brim","Support","Support interface","Support transition","Undefined"}
TOWER = "Prime tower"
NUMBER = r"[-+]?(?:\d+(?:\.\d*)?|\.\d+)"


class RegressionError(ValueError):
    pass


def need(condition, message):
    if not condition:
        raise RegressionError(message)


def decimal(value):
    try:
        n=Decimal(str(value))
    except (InvalidOperation, ValueError):
        raise RegressionError("Invalid numeric evidence") from None
    need(n.is_finite() and n>=0,"Invalid nonnegative numeric evidence")
    return n


def close(a,b,tolerance,label):
    need(abs(decimal(a)-decimal(b))<=decimal(tolerance),f"{label}: {a} vs {b}")


def no_duplicates(pairs):
    obj={}
    for k,v in pairs:
        need(k not in obj,"Duplicate JSON key")
        obj[k]=v
    return obj


def json_bytes(value):
    return json.loads(value, object_pairs_hook=no_duplicates,
                      parse_constant=lambda _: (_ for _ in ()).throw(RegressionError("Nonfinite JSON")))


def color(value):
    need(isinstance(value,str) and re.fullmatch(r"#[0-9A-Fa-f]{6}(?:FF|ff)?",value),"Invalid/unsupported color")
    return value[:7].upper()


def read_archive(path):
    need(path.stat().st_size<=MAX_ARCHIVE,"Archive exceeds test limit")
    with zipfile.ZipFile(path) as z:
        entries=z.infolist()
        names=[v.filename for v in entries]
        need(len(names)==len(set(names)),"Duplicate ZIP entry")
        need(len(entries)<=5000 and sum(v.file_size for v in entries)<=MAX_ARCHIVE,"Archive expansion exceeds test limit")
        gfiles=[n for n in names if re.fullmatch(r"Metadata/plate_[1-9]\d*\.gcode",n)]
        need(len(gfiles)==1,"Expected exactly one sliced plate")
        name=gfiles[0]
        idx=int(re.search(r"plate_(\d+)",name).group(1))
        required=["Metadata/project_settings.config","Metadata/slice_info.config",name,
                  name.replace(".gcode",".statistics.json")]
        need(all(n in names for n in required),"Missing project, plate, G-code or statistics evidence")
        for n in required:
            need(z.getinfo(n).file_size<=MAX_MEMBER,"Member exceeds test limit")
        # Reading only these entries verifies their ZIP CRC. No extraction.
        settings=json_bytes(z.read(required[0]))
        xml=z.read(required[1])
        need(not re.search(rb"<!\s*(?:DOCTYPE|ENTITY)",xml,re.I),"Unsupported XML declaration")
        root=ET.fromstring(xml)
        plates=root.findall("plate")
        need(len(plates)==1,"Expected one plate metadata record")
        plate=plates[0]
        meta={}
        for item in plate.findall("metadata"):
            key=item.get("key")
            need(key and key not in meta,"Missing/duplicate plate metadata key")
            meta[key]=item.get("value")
        need(meta.get("index")==str(idx),"Metadata plate index differs from G-code")
        need(meta.get("outside")=="false","Plate outside status not explicitly false")
        slots={}
        for entry in plate.findall("filament"):
            raw=entry.get("id","")
            need(re.fullmatch(r"[1-9]\d*",raw),"Invalid metadata filament ID")
            fid=int(raw)
            need(fid not in slots,"Duplicate metadata filament ID")
            slots[fid] = {"weight":decimal(entry.get("used_g")), "color":color(entry.get("color")),
                          "material":entry.get("type")}
        need(not plate.findall("mixed_filament"),"Mixed virtual filaments outside this coin fixture")
        warnings=[w.get("msg") for w in plate.findall("warning")]
        need(all(isinstance(w,str) and w for w in warnings),"Unknown slice warning")
        gcode=z.read(name).decode("utf-8",errors="strict")
        stats=json_bytes(z.read(required[3]))
    return settings,meta,slots,warnings,gcode,stats


def footer_weight(gcode):
    grams=re.findall(r"(?m)^; filament used \[g\] = ([^\r\n]+)\s*$",gcode)
    totals=re.findall(r"(?m)^; total filament used \[g\] = ("+NUMBER+r")\s*$",gcode)
    need(len(grams)==len(totals)==1,"Missing/ambiguous G-code filament totals")
    return [decimal(s.strip()) for s in grams[0].split(",")],decimal(totals[0])


def deposition(gcode, first_height):
    """Recognize the known coin's linear moves. Unknown/indirect firmware behavior
    deliberately remains outside scope. Positive XY extrusion is evidence,
    not a collision check or proof of actual physical temperature.
    """
    xyz=[None,None,None]; absolute=True; e_absolute=None; e_position=None
    tool=None; heaters={}; bed=None; role="Custom"
    model=set(); tower=set(); targets={"first":{},"later":{}}; beds={"first":set(),"later":set()}
    for raw in gcode.splitlines():
        tag=re.match(r"^;\s*(?:FEATURE|TYPE):\s*(.*?)\s*$",raw)
        if tag:
            role=tag.group(1)
        body=raw.split(";",1)[0].strip().upper()
        if not body: continue
        m=re.match(r"^([GMT]\d+)(?:\s|$)",body)
        if not m: continue  # arbitrary firmware macros not evaluated
        op=m.group(1)
        params={k:float(v) for k,v in re.findall(r"([A-Z])("+NUMBER+r")",body[len(op):])}
        if op.startswith("T"):
            tool=int(op[1:]);e_position=None
        elif op=="G90": absolute=True
        elif op=="G91": absolute=False
        elif op in ("M82","M83"):
            e_absolute=op=="M82"
            if not e_absolute:e_position=None
        elif op=="G92":
            for i,key in enumerate("XYZ"):
                if key in params:xyz[i]=params[key]
            if "E" in params:e_position=params["E"]
        elif op in ("M104","M109"):
            tgt=params.get("S",params.get("R"))
            heater=params.get("T",tool)
            if tgt is not None and heater is not None and int(heater)==heater:
                heaters[int(heater)]=tgt
        elif op in ("M140","M190"):
            bed=params.get("S",params.get("R",bed))
        elif op in ("G0","G1","G2","G3"):
            oldxyz=xyz[:]
            for i,key in enumerate("XYZ"):
                if key in params:
                    xyz[i]=params[key] if absolute else (None if xyz[i] is None else xyz[i]+params[key])
            delta=None
            if "E" in params and e_absolute is not None:
                delta=params["E"] if not e_absolute else (None if e_position is None else params["E"]-e_position)
                if e_absolute:e_position=params["E"]
            tagged=role in MODEL_ROLES or role==TOWER
            if op in ("G2","G3") and tagged and "E" in params:
                raise RegressionError("Arc extrusion is outside the linear coin fixture")
            if not tagged and role not in OTHER_ROLES and "E" in params and ("X" in params or "Y" in params):
                raise RegressionError("Unsupported extrusion role")
            if tagged and "E" in params and ("X" in params or "Y" in params):
                need(delta is not None,"Unresolved extrusion mode or absolute E coordinate")
                if delta<=0:continue
                need(all(x is not None for x in [*oldxyz[:2],*xyz]),"Unresolved deposition coordinates")
                if xyz[:2]==oldxyz[:2]:continue
                need(tool is not None,"Unresolved active tool at deposition")
                if role==TOWER:tower.add(tool)
                else:
                    model.add(tool)
                    layer="first" if abs(xyz[2]-first_height)<=0.015 else "later"
                    need(xyz[2]>=first_height-0.015,"Model deposition below first layer")
                    need(tool in heaters and bed is not None,"Unresolved heater target at model deposition")
                    targets[layer].setdefault(tool,set()).add(heaters[tool])
                    beds[layer].add(bed)
    return model,tower,targets,beds


def check_archive(path, baseline):
    need(baseline.get("approved") is True,"Baseline not approved; pin real input and review results first")
    need(re.fullmatch(r"[a-f0-9]{64}",baseline.get("input_sha256") or ""),"Missing pinned source input SHA-256")
    settings,meta,xml,warnings,gcode,stats=read_archive(path)
    protected={"printer_model","printer_settings_id","print_settings_id","filament_settings_id",
               "curr_bed_type","nozzle_temperature","nozzle_temperature_initial_layer",
               "textured_plate_temp","textured_plate_temp_initial_layer"}
    need(protected<=set(baseline["settings"]),"Baseline must pin protected machine/process/filament settings")
    for key,expected in baseline["settings"].items():
        need(key in settings and expected is not None and settings[key]==expected,f"Effective setting differs: {key}")
    need(str(settings.get("enable_prime_tower"))=="1","Prime tower export metadata disabled")
    need(str(settings.get("single_extruder_multi_material"))=="0","Not dedicated-nozzle mode")
    wanted={int(i):s for i,s in baseline["slots"].items()}
    num=baseline["configured_slots"]
    need(type(num) is int and 1<=num<=16,"Invalid configured slot count")
    need(len(settings.get("filament_colour",[]))==num and len(settings.get("filament_type",[]))==num,
         "Configured slot count differs")
    ids=set(wanted)
    for fid,slot in wanted.items():
        need(1<=fid<=num,"Invalid expected filament ID")
        need(color(settings["filament_colour"][fid-1])==color(slot["color"]) and
             settings["filament_type"][fid-1]==slot["material"],"Effective material/color differs")
        need(fid in xml and xml[fid]["color"]==color(slot["color"]) and xml[fid]["material"]==slot["material"],
             "Slice metadata material/color differs")
    need(set(fid for fid,x in xml.items() if x["weight"]>0)==ids,"Slice metadata used tools differ")
    need(all(1<=fid<=num for fid in xml),"Unexpected metadata slot")
    need(set(warnings)==set(baseline["reviewed_warnings"]),"Slice warnings changed; review required")
    need(stats["version"]==1 and stats["units"]=={"time":"s","length":"mm","volume":"mm3","weight":"g"},
         "Unsupported statistics schema/units")
    summary=stats["summary"]; filaments={}
    for item in summary["filaments"]:
        fid=item["id"]
        need(type(fid) is int and 1<=fid<=num and fid not in filaments,"Invalid/duplicate statistics filament ID")
        filaments[fid]=item
    need({fid for fid,item in filaments.items() if decimal(item["weight"])>0}==ids,"Statistics used tools differ")
    grams,g_total=footer_weight(gcode)
    need(len(grams)<=num and {i+1 for i,w in enumerate(grams) if w>0}==ids,"G-code footer used tools differ")
    tower_weight=Decimal(0); model_weight=Decimal(0)
    for fid in sorted(ids):
        row=filaments[fid]
        weight=decimal(row["weight"]); tower=decimal(row["prime_tower"]["weight"]); model=decimal(row["model"]["weight"])
        need(tower>0 and model>0,"Expected model and prime tower material per used slot")
        need(tower+model<=weight+Decimal("0.0002"),"Statistics components exceed total")
        tower_weight+=tower;model_weight+=model
        close(xml[fid]["weight"],weight,baseline["cross_source_tolerance_g"],f"Tool {fid} XML/statistics mass")
        close(grams[fid-1],weight,baseline["cross_source_tolerance_g"],f"Tool {fid} G-code/statistics mass")
        if "reference_g" in wanted[fid]:
            close(weight,wanted[fid]["reference_g"],wanted[fid]["tolerance_g"],f"Tool {fid} reference drift")
    total=decimal(summary["weight"])
    close(sum(decimal(x["weight"]) for x in filaments.values()),total,"0.001","Statistics per-tool sum")
    close(sum(x["weight"] for x in xml.values()),total,baseline["total_tolerance_g"],"XML per-tool sum")
    close(meta.get("weight"),total,baseline["total_tolerance_g"],"XML plate weight")
    close(sum(grams),total,baseline["total_tolerance_g"],"G-code per-tool sum")
    close(g_total,total,baseline["total_tolerance_g"],"G-code total")
    need(decimal(summary["features"][TOWER]["weight"])>0,"No prime tower feature in statistics")
    expected_tools={x-1 for x in ids}
    model,tower,targets,beds=deposition(gcode,float(baseline["first_layer_height"]))
    need(model==expected_tools,"Actual model-deposition tools differ")
    need(tower==expected_tools,"Actual prime-tower deposition tools differ")
    for layer in ("first","later"):
        expected={int(k):{float(v)} for k,v in baseline["nozzle_targets"][layer].items()}
        need(targets[layer]==expected,f"Commanded {layer} layer nozzle targets differ")
        need(beds[layer]=={float(baseline["bed_targets"][layer])},f"Commanded {layer} layer bed target differs")
    return {"result":"pass","artifact_sha256":hashlib.sha256(path.read_bytes()).hexdigest(),
            "tools":sorted(model),"tower_tools":sorted(tower),"weight_g":str(total),
            "model_weight_g":str(model_weight),"tower_weight_g":str(tower_weight),
            "time_seconds":str(decimal(summary["time"])),"physical_print_verified":False}


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("archive",type=Path);p.add_argument("baseline",type=Path)
    args=p.parse_args()
    try:
        baseline=json_bytes(args.baseline.read_bytes())
        print(json.dumps(check_archive(args.archive,baseline),indent=2))
    except (RegressionError, KeyError, IndexError, ValueError, TypeError, OSError, zipfile.BadZipFile, ET.ParseError) as exc:
        print("REGRESSION CHECK FAILED: "+str(exc))
        return 1
    return 0


if __name__=="__main__":
    raise SystemExit(main())

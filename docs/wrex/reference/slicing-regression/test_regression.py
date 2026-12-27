"""Synthetic export fixtures only: intentionally incomplete, NOT printable G-code."""
import copy
import hashlib
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET
import zipfile

from check_slice import check_archive, RegressionError
from run_coin import run

SETTINGS={"printer_model":"Flashforge Creator 5 Pro","printer_settings_id":"Synthetic C5P",
          "print_settings_id":"Synthetic 0.2mm","filament_settings_id":["Fixture PETG"]*4,
          "curr_bed_type":"Textured PEI Plate","nozzle_temperature":["260"]*4,
          "nozzle_temperature_initial_layer":["270"]*4,
          "textured_plate_temp":["70"]*4,"textured_plate_temp_initial_layer":["70"]*4,
          "enable_prime_tower":"1","single_extruder_multi_material":"0",
          "filament_colour":["#000000","#FFFFFF","#FF0000","#0000FF"],"filament_type":["PETG"]*4}
SLOTS={"1":{"material":"PETG","color":"#000000","reference_g":2.44,"tolerance_g":0.05},
       "2":{"material":"PETG","color":"#FFFFFF","reference_g":0.30,"tolerance_g":0.04},
       "3":{"material":"PETG","color":"#FF0000","reference_g":0.14,"tolerance_g":0.03}}
BASELINE={"approved":True,"reference":"synthetic-extract-only","input_sha256":"a"*64,
          "settings":{k:v for k,v in SETTINGS.items() if k not in ("filament_colour","filament_type")},
          "slots":SLOTS,"configured_slots":4,"first_layer_height":.2,
          "reviewed_warnings":["bed_temperature_too_high_than_filament"],
          "cross_source_tolerance_g":.03,"total_tolerance_g":.06,
          "nozzle_targets":{"first":{"0":270},"later":{"0":260,"1":260,"2":260}},
          "bed_targets":{"first":70,"later":70}}
GCODE = """; SYNTHETIC TEST TEXT ONLY -- NOT A PRINT FILE
G90
M83
T0
M104 T0 S270
M140 S70
G1 X10 Y10 Z0.2
; FEATURE: Outer wall
G1 X11 Y10 E0.1
; FEATURE: Prime tower
G1 X15 Y10 E0.1
; FEATURE: Custom
G1 Z0.4
M104 T0 S260
; FEATURE: Top surface
G1 X16 Y10 E0.1
T1
M104 T1 S260
; FEATURE: Prime tower
G1 X17 Y10 E0.1
; FEATURE: Top surface
G1 X18 Y10 E0.1
T2
M104 T2 S260
; FEATURE: Prime tower
G1 X19 Y10 E0.1
; FEATURE: Top surface
G1 X20 Y10 E0.1
; filament used [g] = 2.44, 0.30, 0.14
; total filament used [g] = 2.88
"""

def stats_fixture():
    rows=[]
    for i,weight,mod,tower in [(1,2.44,1.69,.75),(2,.30,.06,.24),(3,.14,.02,.12)]:
        rows.append({"id":i,"weight":weight,"model":{"weight":mod},"prime_tower":{"weight":tower}})
    return {"version":1,"units":{"time":"s","length":"mm","volume":"mm3","weight":"g"},
            "summary":{"weight":2.88,"time":483,"filaments":rows,"features":{"Prime tower":{"weight":1.11}}}}

def xml_fixture():
    root=ET.Element("config");p=ET.SubElement(root,"plate")
    for key,v in [("index","1"),("outside","false"),("weight","2.88"),("prediction","483")]:
        ET.SubElement(p,"metadata",key=key,value=v)
    for i,slot in SLOTS.items():
        ET.SubElement(p,"filament",id=i,type=slot["material"],color=slot["color"],used_g=str(slot["reference_g"]))
    ET.SubElement(p,"warning",msg="bed_temperature_too_high_than_filament")
    return root


class RegressionTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory()
        self.path=Path(self.tmp.name)/"fixture.3mf"
        self.settings=copy.deepcopy(SETTINGS)
        self.baseline=copy.deepcopy(BASELINE)
        self.stats=stats_fixture();self.xml=xml_fixture();self.gcode=GCODE

    def tearDown(self):self.tmp.cleanup()

    def fixture(self, omit=None, extra_plate=False):
        files={"Metadata/project_settings.config":json.dumps(self.settings),
               "Metadata/slice_info.config":ET.tostring(self.xml),
               "Metadata/plate_1.statistics.json":json.dumps(self.stats),
               "Metadata/plate_1.gcode":self.gcode}
        if extra_plate:files["Metadata/plate_2.gcode"]=self.gcode
        with zipfile.ZipFile(self.path,"w") as out:
            for k,v in files.items():
                if k!=omit:out.writestr(k,v)
        return self.path

    def assert_failure(self, text, **kw):
        with self.assertRaisesRegex(RegressionError,text):
            check_archive(self.fixture(**kw),self.baseline)

    def test_known_three_color_synthetic_export(self):
        result=check_archive(self.fixture(),self.baseline)
        self.assertEqual(result["tools"],[0,1,2])
        self.assertEqual(result["tower_tools"],[0,1,2])
        self.assertEqual(result["weight_g"],"2.88")
        self.assertFalse(result["physical_print_verified"])

    def test_unapproved_artifact_baseline(self):
        self.baseline["approved"]=False
        self.assert_failure("Baseline not approved")

    def test_foreign_machine_process_and_filament_settings(self):
        for key in ("printer_settings_id","print_settings_id","filament_settings_id"):
            with self.subTest(key=key):
                self.settings=copy.deepcopy(SETTINGS)
                self.settings[key]="foreign"
                self.assert_failure("Effective setting differs")

    def test_tower_disabled_in_export_metadata(self):
        self.baseline["settings"].pop("enable_prime_tower")
        self.settings["enable_prime_tower"]="0"
        self.assert_failure("Prime tower export metadata disabled")

    def test_tower_enabled_but_missing_toolpaths(self):
        self.gcode=self.gcode.replace("; FEATURE: Prime tower","; FEATURE: Custom")
        self.assert_failure("Actual prime-tower deposition tools differ")

    def test_tower_travel_does_not_count_as_extrusion(self):
        self.gcode=self.gcode.replace("X15 Y10 E0.1","X15 Y10 E0").replace("X17 Y10 E0.1","X17 Y10 E-0.1")
        self.assert_failure("Actual prime-tower deposition tools differ")

    def test_wrong_material_color(self):
        self.settings["filament_colour"][2]="#0000FF"
        self.assert_failure("Effective material/color differs")

    def test_unused_fourth_tool_cannot_deposit(self):
        self.gcode=self.gcode.replace("T2\nM104 T2 S260","T3\nM104 T3 S260")
        self.assert_failure("Actual model-deposition tools differ")

    def test_nozzle_first_layer_target_regression(self):
        self.gcode=self.gcode.replace("M104 T0 S270","M104 T0 S250")
        self.assert_failure("Commanded first layer nozzle targets differ")

    def test_bed_target_regression(self):
        self.gcode=self.gcode.replace("M140 S70","M140 S60")
        self.assert_failure("Commanded first layer bed target differs")

    def test_gcode_metadata_weight_disagreement(self):
        self.gcode=self.gcode.replace("2.44, 0.30, 0.14","1.69, 0.07, 0.02")
        self.assert_failure("G-code/statistics mass")

    def test_slice_metadata_weight_disagreement(self):
        self.xml.find("plate/filament").set("used_g","1.69")
        self.assert_failure("XML/statistics mass")

    def test_prime_tower_stats_disagree(self):
        self.stats["summary"]["filaments"][1]["prime_tower"]["weight"]=0
        self.assert_failure("Expected model and prime tower material")

    def test_unreviewed_warning(self):
        ET.SubElement(self.xml.find("plate"),"warning",msg="gcode_path_conflict")
        self.assert_failure("Slice warnings changed")

    def test_missing_statistics_not_a_pass(self):
        self.assert_failure("Missing project",omit="Metadata/plate_1.statistics.json")

    def test_multiple_plates_not_coin_fixture(self):
        self.assert_failure("Expected exactly one sliced plate",extra_plate=True)

    def test_ambiguous_extrusion_mode(self):
        self.gcode=self.gcode.replace("M83\n","")
        self.assert_failure("Unresolved extrusion mode")

    def test_unresolved_temperature(self):
        self.gcode=self.gcode.replace("M140 S70\n","")
        self.assert_failure("Unresolved heater target")

    def test_arc_disabled_reference_guard(self):
        self.gcode=self.gcode.replace("G1 X11 Y10 E0.1","G2 X11 Y10 E0.1")
        self.assert_failure("Arc extrusion")

    def test_runner_blocks_unpinned_input_without_executing(self):
        root=Path(self.tmp.name)
        exe=root/"synthetic-exe";exe.write_text("NOT AN EXECUTABLE")
        model=root/"coin.3mf";model.write_bytes(b"different bytes")
        config=root/"baseline.json";config.write_text(json.dumps(self.baseline))
        with patch("run_coin.subprocess.run") as process:
            with self.assertRaisesRegex(RegressionError,"SHA-256 mismatch"):
                run(exe,model,config,root/"work")
            process.assert_not_called()
        self.assertFalse((root/"work").exists())


if __name__=="__main__":
    unittest.main()

"""Only synthetic SQLite data; no files from WREX/Orca or network access."""
import sqlite3
import tempfile
from pathlib import Path
import unittest

from farm import Farm, FarmError

SLICE = "a"*64
MANIFEST = {
    "slice_hash": SLICE, "estimated_seconds": 483,
    "tools": [
        {"tool":0,"material":"PETG","color":"Black","estimate_mg":2440},
        {"tool":1,"material":"PETG","color":"White","estimate_mg":300},
        {"tool":2,"material":"PETG","color":"Red","estimate_mg":140}
    ]
}
MAPPING = {0:"black",1:"white",2:"red"}
ESTIMATE = {0:{"mg":2440,"basis":"estimate"},1:{"mg":300,"basis":"estimate"},2:{"mg":140,"basis":"estimate"}}


class FarmTests(unittest.TestCase):
    def setUp(self):
        self.conn=sqlite3.connect(":memory:")
        self.farm=Farm(self.conn)
        self.farm.create_printer("c5","Creator 5 Pro",4)
        self.farm.create_printer("k1","K1 Max",1)
        for color, mg in (("black",100000),("white",10000),("red",10000)):
            self.farm.create_spool(color,"PETG",color,"opening-"+color,mg)

    def tearDown(self):
        self.conn.close()

    def queue(self, plate_ids=None):
        return self.farm.queue_reviewed_job("coin","WREX coin",MANIFEST,plate_ids or ["plate"],confirmed=True)

    def start(self):
        self.queue()
        self.farm.assign("plate","c5",geometry_confirmed=True)
        self.farm.confirm_clear("c5",confirmed=True)
        self.farm.record_manual_start("a1","plate",SLICE,MAPPING,confirmed=True,authority="local")

    def complete(self):
        return self.farm.reconcile("a1","finished",ESTIMATE,confirmed=True,authority="local",elapsed_seconds=483)

    def balances(self):
        return [self.farm.spool_balance(s) for s in ("black","white","red")]

    def test_spool_addition_creates_catalog_and_replay_is_stable(self):
        rows=self.farm.catalog()
        self.assertEqual(len(rows),3)
        self.assertEqual(rows[0]["remaining_mg"],100000)
        self.assertFalse(self.farm.create_spool("black","PETG","Black","opening-black",100000))
        self.assertEqual(self.farm.spool_balance("black"),100000)
        with self.assertRaisesRegex(FarmError,"conflicting_replay"):
            self.farm.create_spool("black","PETG","Black","opening-black",101000)

    def test_refill_and_correction_use_single_ledger(self):
        self.assertTrue(self.farm.adjust_stock("refill1","white","refill",2000,"new filament"))
        self.assertFalse(self.farm.adjust_stock("refill1","white","refill",2000,"new filament"))
        self.assertEqual(self.farm.spool_balance("white"),12000)
        with self.assertRaisesRegex(FarmError,"stock_review_required"):
            self.farm.adjust_stock("bad","white","correction",-12001,"weighed spool")
        self.assertEqual(self.farm.spool_balance("white"),12000)
        self.farm.adjust_stock("correct","white","correction",-1000,"weighed spool")
        self.assertEqual(self.farm.spool_balance("white"),11000)

    def test_single_ledger_catalog_aggregates_same_material(self):
        self.farm.create_spool("black2","PETG","Black","opening-black2",20000)
        black=[r for r in self.farm.catalog() if r["color"]=="black"][0]
        self.assertEqual((black["spool_count"],black["remaining_mg"]),(2,120000))

    def test_file_first_identical_plates_and_replay(self):
        self.assertTrue(self.queue(["p1","p2"]))
        self.assertFalse(self.queue(["p1","p2"]))
        rows=self.farm.queue()
        self.assertEqual([r["id"] for r in rows],["p1","p2"])
        self.assertEqual([r["estimated_seconds"] for r in rows],[483,483])
        self.assertEqual([r["status"] for r in rows],["queued","queued"])
        with self.assertRaisesRegex(FarmError,"conflicting_replay"):
            self.queue(["p1"])

    def test_unreviewed_manifest_cannot_create_job(self):
        with self.assertRaisesRegex(FarmError,"review_required"):
            self.farm.queue_reviewed_job("coin","Coin",MANIFEST,["p"],confirmed=False)
        self.assertEqual(self.farm.queue(),[])

    def test_geometry_and_tool_capacity_gate(self):
        self.queue()
        with self.assertRaisesRegex(FarmError,"geometry_review_required"):
            self.farm.assign("plate","c5",geometry_confirmed=False)
        with self.assertRaisesRegex(FarmError,"tool_capacity"):
            self.farm.assign("plate","k1",geometry_confirmed=True)

    def test_start_requires_clearance_exact_slice_and_mapping(self):
        self.queue()
        self.farm.assign("plate","c5",geometry_confirmed=True)
        with self.assertRaisesRegex(FarmError,"clearance_review_required"):
            self.farm.record_manual_start("a1","plate",SLICE,MAPPING,confirmed=True,authority="local")
        self.farm.confirm_clear("c5",confirmed=True)
        with self.assertRaisesRegex(FarmError,"slice_mismatch"):
            self.farm.record_manual_start("a1","plate","b"*64,MAPPING,confirmed=True,authority="local")
        with self.assertRaisesRegex(FarmError,"material_mismatch"):
            self.farm.record_manual_start("a1","plate",SLICE,{0:"white",1:"black",2:"red"},confirmed=True,authority="local")
        with self.assertRaisesRegex(FarmError,"duplicate_spool"):
            self.farm.record_manual_start("a1","plate",SLICE,{0:"black",1:"black",2:"red"},confirmed=True,authority="local")
        self.assertEqual(self.farm.queue()[0]["status"],"assigned")
        self.assertEqual(self.balances(),[100000,10000,10000])

    def test_multiple_printers_do_not_share_active_spool(self):
        self.start()
        self.farm.queue_reviewed_job("second","Coin 2",dict(MANIFEST,tools=MANIFEST["tools"][:1]),["p2"],confirmed=True)
        self.farm.assign("p2","k1",geometry_confirmed=True)
        self.farm.confirm_clear("k1",confirmed=True)
        with self.assertRaisesRegex(FarmError,"spool_in_use"):
            self.farm.record_manual_start("a2","p2",SLICE,{0:"black"},confirmed=True,authority="local")

    def test_three_color_reconciliation_is_atomic_and_idempotent(self):
        self.start()
        self.assertTrue(self.complete())
        self.assertEqual(self.balances(),[97560,9700,9860])
        self.assertEqual(self.farm.queue()[0]["status"],"needs_inspection")
        self.assertFalse(self.complete())
        self.assertEqual(self.balances(),[97560,9700,9860])
        self.assertEqual(self.conn.execute("SELECT COUNT(*) FROM consumption").fetchone()[0],3)
        with self.assertRaisesRegex(FarmError,"conflicting_replay"):
            self.farm.reconcile("a1","finished",ESTIMATE,confirmed=True,authority="local",elapsed_seconds=484)

    def test_failure_halfway_through_transaction_rolls_back_everything(self):
        self.start()
        self.conn.execute("CREATE TEMP TRIGGER force_failure BEFORE INSERT ON consumption WHEN new.tool=1 "
                          "BEGIN SELECT RAISE(ABORT,'simulated transaction error'); END")
        with self.assertRaises(sqlite3.IntegrityError):
            self.complete()
        self.assertEqual(self.balances(),[100000,10000,10000])
        self.assertEqual(self.conn.execute("SELECT COUNT(*) FROM terminal").fetchone()[0],0)
        self.assertEqual(self.conn.execute("SELECT COUNT(*) FROM consumption").fetchone()[0],0)
        self.assertEqual(self.farm.queue()[0]["status"],"active")
        self.conn.execute("DROP TRIGGER force_failure")
        self.assertTrue(self.complete())

    def test_inspection_never_deducts_and_clearance_remains_separate(self):
        self.start()
        self.complete()
        with self.assertRaisesRegex(FarmError,"inspection_or_print_pending"):
            self.farm.confirm_clear("c5",confirmed=True)
        self.assertTrue(self.farm.inspect("a1","accepted",confirmed=True))
        self.assertFalse(self.farm.inspect("a1","accepted",confirmed=True))
        self.assertEqual(self.balances(),[97560,9700,9860])
        self.assertEqual(self.conn.execute("SELECT clear_confirmed FROM printer WHERE id='c5'").fetchone()[0],0)
        with self.assertRaisesRegex(FarmError,"conflicting_replay"):
            self.farm.inspect("a1","rejected",confirmed=True)
        self.farm.confirm_clear("c5",confirmed=True)
        self.assertEqual(self.conn.execute("SELECT clear_confirmed FROM printer WHERE id='c5'").fetchone()[0],1)

    def test_uncertain_failed_print_explicit_partial_usage_then_requeue(self):
        self.start()
        self.farm.mark_uncertain("a1")
        self.assertEqual(self.farm.queue()[0]["status"],"uncertain")
        with self.assertRaisesRegex(FarmError,"invalid_estimate"):
            self.farm.reconcile("a1","failed",ESTIMATE,confirmed=True,authority="local")
        actual={0:{"mg":10,"basis":"actual"},1:{"mg":0,"basis":"actual"},2:{"mg":0,"basis":"actual"}}
        self.farm.reconcile("a1","failed",actual,confirmed=True,authority="local")
        self.farm.inspect("a1","rejected",confirmed=True)
        self.farm.requeue_rejected("plate",confirmed=True)
        self.assertEqual(self.balances(),[99990,10000,10000])
        self.assertEqual(self.farm.queue()[0]["status"],"queued")

    def test_stock_shortage_and_foreign_authority_block_all_debits(self):
        self.start()
        with self.assertRaisesRegex(FarmError,"local_review_required"):
            self.farm.reconcile("a1","finished",ESTIMATE,confirmed=True,authority="hosted")
        actual={0:{"mg":100,"basis":"actual"},1:{"mg":10001,"basis":"actual"},2:{"mg":0,"basis":"actual"}}
        with self.assertRaisesRegex(FarmError,"stock_review_required"):
            self.farm.reconcile("a1","finished",actual,confirmed=True,authority="local")
        self.assertEqual(self.balances(),[100000,10000,10000])

    def test_ledger_rows_are_immutable(self):
        self.start()
        self.complete()
        for statement in ("UPDATE consumption SET used_mg=0","DELETE FROM adjustment","DELETE FROM binding",
                          "UPDATE terminal SET outcome='failed'"):
            with self.assertRaises(sqlite3.IntegrityError):
                self.conn.execute(statement)
        self.assertEqual(self.balances(),[97560,9700,9860])

    def test_maintenance_independent_of_job(self):
        self.farm.record_maintenance("maint1","c5","maintenance","Replaced nozzle")
        self.assertEqual(self.conn.execute("SELECT note FROM maintenance").fetchone()[0],"Replaced nozzle")
        self.assertEqual(self.balances(),[100000,10000,10000])

    def test_disposable_file_reopens_and_two_connections_observe_ledger(self):
        with tempfile.TemporaryDirectory() as d:
            db=Path(d)/"farm.sqlite"
            c1=sqlite3.connect(db)
            f1=Farm(c1)
            f1.create_spool("s","PETG","black","opening-s",1000)
            c2=sqlite3.connect(db)
            f2=Farm(c2)
            f2.adjust_stock("refill","s","refill",1000,"refill")
            self.assertFalse(f1.adjust_stock("refill","s","refill",1000,"refill"))
            c1.close();c2.close()
            c3=sqlite3.connect(db)
            try:
                self.assertEqual(Farm(c3).spool_balance("s"),2000)
            finally:
                c3.close()

    def test_unrelated_db_is_never_initialized(self):
        with sqlite3.connect(":memory:") as other:
            other.execute("CREATE TABLE existing_user_data (name TEXT)")
            with self.assertRaisesRegex(FarmError,"foreign_database"):
                Farm(other)
            self.assertIsNone(other.execute("SELECT name FROM sqlite_master WHERE name='spool'").fetchone())


if __name__ == "__main__":
    unittest.main()

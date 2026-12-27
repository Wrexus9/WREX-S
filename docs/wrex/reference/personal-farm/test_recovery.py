"""Disposable recovery tests. All paths are fresh test directories."""
import hashlib
import json
from contextlib import closing
from pathlib import Path
import sqlite3
import tempfile
import unittest
from unittest import mock

from farm import Farm, FarmError
from recovery import create_backup, verify_backup, stage_restore, APP_ID, HELD_APP_ID
from test_farm import SLICE, MANIFEST, MAPPING, ESTIMATE


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.live = self.root / "live.sqlite"
        self.conn = sqlite3.connect(self.live)
        self.farm = Farm(self.conn)
        self.farm.create_printer("c5","C5P",4)
        for s,mg in (("black",100000),("white",10000),("red",10000)):
            self.farm.create_spool(s,"PETG",s,"opening-"+s,mg)
        self.backup = self.root / "backup"
        self.held = self.root / "held"

    def tearDown(self):
        self.conn.close()
        self.temp.cleanup()

    def start(self):
        self.farm.queue_reviewed_job("coin","coin",MANIFEST,["plate"],confirmed=True)
        self.farm.assign("plate","c5",geometry_confirmed=True)
        self.farm.confirm_clear("c5",confirmed=True)
        self.farm.record_manual_start("a1","plate",SLICE,MAPPING,confirmed=True,authority="local")

    def finish(self):
        self.farm.reconcile("a1","finished",ESTIMATE,confirmed=True,authority="local",elapsed_seconds=483)

    def test_snapshot_can_be_verified_and_is_independent_of_later_refill(self):
        self.start()
        self.finish()
        m = create_backup(self.conn,self.backup)
        self.farm.adjust_stock("refill","black","refill",5000,"later refill")
        self.assertEqual(verify_backup(self.backup),m)
        with closing(sqlite3.connect(self.backup/"farm.sqlite")) as snapshot:
            self.assertEqual(Farm(snapshot).spool_balance("black"),97560)
        self.assertEqual(self.farm.spool_balance("black"),102560)

    def test_exact_finished_multicolor_ledger_and_inspection_preserved_on_held_copy(self):
        self.start()
        self.finish()
        self.farm.inspect("a1","accepted",confirmed=True)
        self.farm.confirm_clear("c5",confirmed=True)
        manifest = create_backup(self.conn,self.backup)
        report = stage_restore(self.backup,self.held)
        self.assertTrue(report["review_required"])
        self.assertFalse(report["activation_supported"])
        self.assertEqual(report["source_sha256"],manifest["sha256"])
        self.assertEqual(report["consumption_rows"],3)
        with closing(sqlite3.connect(self.held/"held.sqlite")) as candidate:
            self.assertEqual(candidate.execute("PRAGMA application_id").fetchone()[0],HELD_APP_ID)
            self.assertEqual(candidate.execute("SELECT COUNT(*) FROM inspection").fetchone()[0],1)
            self.assertEqual(candidate.execute("SELECT clear_confirmed FROM printer").fetchone()[0],0)
            self.assertEqual(dict(candidate.execute("SELECT id,remaining_mg FROM balance")),
                             {"black":97560,"white":9700,"red":9860})
            with self.assertRaisesRegex(FarmError,"foreign_database_or_version"):
                Farm(candidate)
        self.assertEqual(self.conn.execute("SELECT clear_confirmed FROM printer").fetchone()[0],1)
        self.assertEqual(self.conn.execute("PRAGMA application_id").fetchone()[0],APP_ID)
        self.assertEqual(verify_backup(self.backup),manifest)

    def test_active_attempt_becomes_uncertain_without_deduction_only_in_copy(self):
        self.start()
        create_backup(self.conn,self.backup)
        self.assertEqual(stage_restore(self.backup,self.held)["pending_attempts"],1)
        with closing(sqlite3.connect(self.held/"held.sqlite")) as candidate:
            self.assertEqual(candidate.execute("SELECT status FROM plate").fetchone()[0],"uncertain")
            self.assertEqual(candidate.execute("SELECT status FROM attempt").fetchone()[0],"uncertain")
            self.assertEqual(candidate.execute("SELECT COUNT(*) FROM consumption").fetchone()[0],0)
            self.assertEqual(dict(candidate.execute("SELECT id,remaining_mg FROM balance")),
                             {"black":100000,"white":10000,"red":10000})
        self.assertEqual(self.farm.queue()[0]["status"],"active")

    def test_pending_inspection_keeps_terminal_evidence_without_autoaccept(self):
        self.start();self.finish()
        create_backup(self.conn,self.backup)
        self.assertEqual(stage_restore(self.backup,self.held)["pending_attempts"],1)
        with closing(sqlite3.connect(self.held/"held.sqlite")) as candidate:
            self.assertEqual(candidate.execute("SELECT status FROM plate").fetchone()[0],"needs_inspection")
            self.assertEqual(candidate.execute("SELECT COUNT(*) FROM terminal").fetchone()[0],1)
            self.assertEqual(candidate.execute("SELECT COUNT(*) FROM consumption").fetchone()[0],3)
            self.assertEqual(candidate.execute("SELECT COUNT(*) FROM inspection").fetchone()[0],0)

    def test_wal_snapshot_includes_committed_rows_without_copying_sidecars(self):
        self.assertEqual(self.conn.execute("PRAGMA journal_mode=WAL").fetchone()[0],"wal")
        self.conn.execute("PRAGMA wal_autocheckpoint=0")
        self.farm.adjust_stock("refill","black","refill",1234,"committed WAL refill")
        self.assertTrue(Path(str(self.live)+"-wal").exists())
        create_backup(self.conn,self.backup)
        self.assertEqual(sorted(p.name for p in self.backup.iterdir()),["farm.sqlite","manifest.json"])
        with closing(sqlite3.connect(self.backup/"farm.sqlite")) as snapshot:
            self.assertEqual(Farm(snapshot).spool_balance("black"),101234)

    def test_open_write_transaction_rejected_before_creating_destination(self):
        self.conn.execute("BEGIN IMMEDIATE")
        try:
            with self.assertRaisesRegex(FarmError,"open_transaction"):
                create_backup(self.conn,self.backup)
            self.assertFalse(self.backup.exists())
        finally:
            self.conn.rollback()

    def test_unrelated_or_future_version_rejected_without_mutation(self):
        with closing(sqlite3.connect(":memory:")) as other:
            other.execute("CREATE TABLE unrelated (value TEXT)")
            with self.assertRaisesRegex(FarmError,"foreign_database_or_version"):
                create_backup(other,self.backup)
        self.conn.execute("PRAGMA user_version=2")
        with self.assertRaisesRegex(FarmError,"foreign_database_or_version"):
            create_backup(self.conn,self.backup)
        self.assertFalse(self.backup.exists())

    def test_no_existing_destination_is_overwritten(self):
        create_backup(self.conn,self.backup)
        before = (self.backup/"manifest.json").read_bytes()
        with self.assertRaisesRegex(FarmError,"destination_exists"):
            create_backup(self.conn,self.backup)
        with self.assertRaisesRegex(FarmError,"destination_exists"):
            stage_restore(self.backup,self.backup)
        self.assertEqual((self.backup/"manifest.json").read_bytes(),before)
        self.held.mkdir()
        (self.held/"keep.txt").write_text("keep")
        with self.assertRaisesRegex(FarmError,"destination_exists"):
            stage_restore(self.backup,self.held)
        self.assertEqual((self.held/"keep.txt").read_text(),"keep")

    def test_interrupted_backup_without_manifest_is_not_usable(self):
        with mock.patch("recovery._publish_json",side_effect=OSError("simulated interruption")):
            with self.assertRaises(OSError):
                create_backup(self.conn,self.backup)
        self.assertTrue((self.backup/"farm.sqlite").exists())
        with self.assertRaisesRegex(FarmError,"missing_or_invalid_manifest"):
            verify_backup(self.backup)
        with self.assertRaisesRegex(FarmError,"missing_or_invalid_manifest"):
            stage_restore(self.backup,self.held)
        self.assertFalse(self.held.exists())

    def test_corrupted_bytes_refused_without_creating_restore(self):
        create_backup(self.conn,self.backup)
        (self.backup/"farm.sqlite").write_bytes(b"corrupt")
        with self.assertRaisesRegex(FarmError,"backup_digest_mismatch"):
            stage_restore(self.backup,self.held)
        self.assertFalse(self.held.exists())

    def test_corrupt_database_even_with_recomputed_digest_fails(self):
        create_backup(self.conn,self.backup)
        corrupt=b"not a sqlite database"
        (self.backup/"farm.sqlite").write_bytes(corrupt)
        p=self.backup/"manifest.json"
        m=json.loads(p.read_text());m["sha256"]=hashlib.sha256(corrupt).hexdigest();m["bytes"]=len(corrupt)
        p.write_text(json.dumps(m))
        with self.assertRaisesRegex(FarmError,"database_integrity_failed"):
            verify_backup(self.backup)

    def test_extra_schema_objects_block_snapshot_and_no_manifest_published(self):
        self.conn.execute("CREATE TABLE accidental_other_data (value TEXT)")
        with self.assertRaisesRegex(FarmError,"schema_mismatch"):
            create_backup(self.conn,self.backup)
        self.assertFalse((self.backup/"manifest.json").exists())

    def test_unexpected_sidecar_blocks_recovery(self):
        create_backup(self.conn,self.backup)
        (self.backup/"farm.sqlite-wal").write_bytes(b"unexpected")
        with self.assertRaisesRegex(FarmError,"unexpected_sidecar"):
            stage_restore(self.backup,self.held)

    def test_bad_manifest_duplicate_key_rejected(self):
        create_backup(self.conn,self.backup)
        p=self.backup/"manifest.json";p.write_text('{"format":"a","format":"b"}')
        with self.assertRaisesRegex(FarmError,"invalid_manifest"):
            verify_backup(self.backup)

    def test_inconsistent_ledger_not_treated_as_recoverable(self):
        self.start()
        self.conn.execute("UPDATE plate SET status='queued' WHERE id='plate'")
        with self.assertRaisesRegex(FarmError,"plate_state_mismatch"):
            create_backup(self.conn,self.backup)
        self.assertFalse((self.backup/"manifest.json").exists())

    def test_older_backup_does_not_overwrite_more_recent_physical_consumption(self):
        self.start();create_backup(self.conn,self.backup);self.finish()
        stage_restore(self.backup,self.held)
        self.assertEqual(self.farm.spool_balance("black"),97560)
        self.assertFalse(self.farm.reconcile("a1","finished",ESTIMATE,confirmed=True,authority="local",elapsed_seconds=483))
        with closing(sqlite3.connect(self.held/"held.sqlite")) as candidate:
            with self.assertRaisesRegex(FarmError,"foreign_database_or_version"):
                Farm(candidate)
            self.assertEqual(candidate.execute("SELECT COUNT(*) FROM consumption").fetchone()[0],0)


if __name__=="__main__":
    unittest.main()

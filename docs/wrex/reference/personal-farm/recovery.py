"""E6 disposable backup/recovery rehearsal; never activates or replaces a database.

Explicit local paths only, standard-library SQLite online backup. A restored
copy has a different application ID, so the existing Farm refuses to open it.
No production data, runtime import, network, cloud sync or printer access.
"""
from contextlib import closing
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import time

from farm import APP_ID, VERSION, MAX_MG, FarmError, canonical, require

HELD_APP_ID = 1465012569
FORMAT = "wrex-e6-backup-v1"
DB_NAME = "farm.sqlite"
MANIFEST = "manifest.json"
REVIEW = "review.json"


def _schema(connection):
    return [tuple(row) for row in connection.execute(
        "SELECT type,name,tbl_name,sql FROM sqlite_master "
        "WHERE name NOT LIKE 'sqlite_%' ORDER BY type,name")]


def _expected_schema():
    with closing(sqlite3.connect(":memory:")) as reference:
        reference.executescript(Path(__file__).with_name("schema.sql").read_text(encoding="utf-8"))
        return _schema(reference)


def _header(connection, application_id=APP_ID):
    app = connection.execute("PRAGMA application_id").fetchone()[0]
    version = connection.execute("PRAGMA user_version").fetchone()[0]
    require(app == application_id and version == VERSION, "foreign_database_or_version")


def _validate(connection, application_id=APP_ID):
    """Check header, schema, SQLite integrity and selected ledger invariants."""
    _header(connection, application_id)
    require([tuple(r) for r in connection.execute("PRAGMA integrity_check")] == [("ok",)],
            "database_integrity_failed")
    require(not connection.execute("PRAGMA foreign_key_check").fetchone(), "foreign_key_failed")
    require(_schema(connection) == _expected_schema(), "schema_mismatch")
    require(not connection.execute(
        "SELECT 1 FROM balance WHERE typeof(remaining_mg)!='integer' OR remaining_mg<0 OR remaining_mg>?",
        (MAX_MG,)).fetchone(), "invalid_stock")
    require(not connection.execute(
        "SELECT 1 FROM attempt a LEFT JOIN terminal t ON t.attempt_id=a.id "
        "LEFT JOIN inspection i ON i.attempt_id=a.id WHERE "
        "(a.status IN ('active','uncertain') AND (t.attempt_id IS NOT NULL OR i.attempt_id IS NOT NULL)) OR "
        "(a.status='needs_inspection' AND (t.attempt_id IS NULL OR i.attempt_id IS NOT NULL)) OR "
        "(a.status IN ('accepted','rejected') AND (t.attempt_id IS NULL OR i.attempt_id IS NULL OR i.decision!=a.status))"
    ).fetchone(), "attempt_evidence_mismatch")
    require(not connection.execute(
        "SELECT 1 FROM attempt a JOIN plate p ON p.id=a.plate_id "
        "WHERE a.status IN ('active','uncertain','needs_inspection') AND "
        "(a.status!=p.status OR p.printer_id IS NULL OR a.printer_id!=p.printer_id)"
    ).fetchone(), "plate_state_mismatch")
    require(not connection.execute(
        "SELECT 1 FROM attempt a WHERE NOT EXISTS(SELECT 1 FROM binding b WHERE b.attempt_id=a.id)"
    ).fetchone(), "missing_attempt_binding")
    for attempt_id, outcome, elapsed, evidence in connection.execute(
        "SELECT attempt_id,outcome,elapsed_seconds,canonical_hash FROM terminal"):
        rows = [tuple(row) for row in connection.execute(
            "SELECT tool,spool_id,used_mg,basis FROM consumption WHERE attempt_id=? ORDER BY tool",
            (attempt_id,))]
        bindings = {r[0]: (r[1],r[2]) for r in connection.execute(
            "SELECT tool,spool_id,estimated_mg FROM binding WHERE attempt_id=?", (attempt_id,))}
        require(set(bindings) == {r[0] for r in rows}, "incomplete_consumption")
        for tool, spool, used, basis in rows:
            require(bindings[tool][0] == spool and
                    (basis == "actual" or (outcome == "finished" and used == bindings[tool][1])),
                    "invalid_consumption_evidence")
        calculated = hashlib.sha256(canonical([outcome,elapsed,rows]).encode()).hexdigest()
        require(evidence == calculated, "completion_hash_mismatch")


def _readonly(path):
    return sqlite3.connect(Path(path).resolve().as_uri() + "?mode=ro", uri=True, timeout=3)


def _sha(path):
    hasher = hashlib.sha256()
    size = 0
    with Path(path).open("rb") as source:
        for chunk in iter(lambda: source.read(1024*1024), b""):
            size += len(chunk)
            hasher.update(chunk)
    return hasher.hexdigest(), size


def _sync_file(path):
    with Path(path).open("rb+") as handle:
        os.fsync(handle.fileno())


def _publish_json(directory, name, data):
    # Manifest/review marker is written last. Partial bundles are unusable.
    temporary = directory / (name + ".tmp")
    with temporary.open("x", encoding="utf-8") as handle:
        json.dump(data, handle, sort_keys=True, indent=2, allow_nan=False)
        handle.write("\n")
        handle.flush()
        os.fsync(handle.fileno())
    os.replace(temporary, directory / name)


def _reserve(directory):
    directory = Path(directory)
    try:
        directory.mkdir(mode=0o700)
    except FileExistsError as exc:
        raise FarmError("destination_exists") from exc
    return directory


def _unique_json(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, "invalid_manifest")
        result[key] = value
    return result


def _read_manifest(directory):
    path = directory / MANIFEST
    require(path.is_file() and not path.is_symlink() and path.stat().st_size <= 8192,
            "missing_or_invalid_manifest")
    try:
        data = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=_unique_json)
    except (OSError, UnicodeError, ValueError) as exc:
        raise FarmError("invalid_manifest") from exc
    require(type(data) is dict and set(data) == {
        "format","app_id","schema_version","created_utc","sha256","bytes"
    }, "invalid_manifest")
    require(data["format"] == FORMAT and type(data["app_id"]) is int and data["app_id"] == APP_ID
            and type(data["schema_version"]) is int and data["schema_version"] == VERSION
            and type(data["bytes"]) is int and data["bytes"] > 0
            and isinstance(data["sha256"],str) and len(data["sha256"]) == 64
            and all(c in "0123456789abcdef" for c in data["sha256"])
            and isinstance(data["created_utc"],str), "invalid_manifest")
    return data


def _validate_file(path, application_id=APP_ID):
    require(path.is_file() and not path.is_symlink(), "missing_database")
    # A published database is self-contained; never open a loose WAL/SHM/journal.
    for suffix in ("-wal","-shm","-journal"):
        require(not Path(str(path)+suffix).exists(), "unexpected_sidecar")
    try:
        with closing(_readonly(path)) as connection:
            _validate(connection, application_id)
    except sqlite3.DatabaseError as exc:
        raise FarmError("database_integrity_failed") from exc


def create_backup(connection, destination, *, timeout_seconds=30):
    """Snapshot current committed state into a new directory; never copy live files."""
    require(not connection.in_transaction, "open_transaction")
    require(type(timeout_seconds) in (int,float) and 0 < timeout_seconds <= 300,
            "invalid_backup_deadline")
    _header(connection)
    directory = _reserve(destination)
    path = directory / DB_NAME
    deadline = time.monotonic() + timeout_seconds

    def progress(_status, _remaining, _total):
        if time.monotonic() >= deadline:
            raise FarmError("backup_timeout")

    with closing(sqlite3.connect(path,timeout=3)) as target:
        connection.backup(target, pages=128, progress=progress, sleep=0.05)
        require(target.execute("PRAGMA journal_mode=DELETE").fetchone()[0].lower()=="delete",
                "self_contained_snapshot_required")
        _validate(target)
    _validate_file(path)
    _sync_file(path)
    digest, size = _sha(path)
    manifest = {"format":FORMAT,"app_id":APP_ID,"schema_version":VERSION,
                "created_utc":datetime.now(timezone.utc).isoformat(),"sha256":digest,"bytes":size}
    _publish_json(directory, MANIFEST, manifest)
    return manifest


def verify_backup(directory):
    directory = Path(directory)
    manifest = _read_manifest(directory)
    path = directory / DB_NAME
    require(path.is_file() and not path.is_symlink(), "missing_database")
    digest, size = _sha(path)
    require((digest,size) == (manifest["sha256"],manifest["bytes"]), "backup_digest_mismatch")
    _validate_file(path)
    return manifest


def stage_restore(backup_directory, destination):
    """Create an isolated review copy, never overwrite or promote a live ledger.

    A snapshot may predate later physical consumption. Even a finished historical
    attempt does not prove the current printer/spool state. The held app ID is an
    additional guard, not authorization against a user editing SQLite manually.
    """
    source = Path(backup_directory)
    manifest = verify_backup(source)
    directory = _reserve(destination)
    path = directory / "held.sqlite"
    with (source / DB_NAME).open("rb") as incoming, path.open("xb") as outgoing:
        shutil.copyfileobj(incoming, outgoing, length=1024*1024)
        outgoing.flush()
        os.fsync(outgoing.fileno())
    require(_sha(path) == (manifest["sha256"],manifest["bytes"]), "backup_digest_mismatch")
    with closing(sqlite3.connect(path,timeout=3,isolation_level=None)) as candidate:
        candidate.execute("PRAGMA foreign_keys=ON")
        _validate(candidate)
        candidate.execute("BEGIN IMMEDIATE")
        try:
            candidate.execute("UPDATE plate SET status='uncertain' WHERE status='active'")
            candidate.execute("UPDATE attempt SET status='uncertain' WHERE status='active'")
            candidate.execute("UPDATE printer SET clear_confirmed=0")
            candidate.execute("PRAGMA application_id="+str(HELD_APP_ID))
            _validate(candidate,HELD_APP_ID)
            candidate.commit()
        except BaseException:
            candidate.rollback()
            raise
        pending = candidate.execute(
            "SELECT COUNT(*) FROM attempt WHERE status IN ('uncertain','needs_inspection')").fetchone()[0]
        consumption_rows = candidate.execute("SELECT COUNT(*) FROM consumption").fetchone()[0]
    _validate_file(path,HELD_APP_ID)
    _sync_file(path)
    digest,size = _sha(path)
    report = {"format":"wrex-e6-held-restore-v1","source_sha256":manifest["sha256"],
              "held_sha256":digest,"held_bytes":size,"pending_attempts":pending,
              "consumption_rows":consumption_rows,"review_required":True,"activation_supported":False}
    _publish_json(directory, REVIEW, report)
    return report

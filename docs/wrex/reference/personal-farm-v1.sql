-- DRAFT / NOT A MIGRATION. Review and test against existing WREX before use.
PRAGMA foreign_keys=ON;
BEGIN;
CREATE TABLE local_printer (
  id TEXT PRIMARY KEY, label TEXT NOT NULL,
  binding_id TEXT UNIQUE, provider TEXT, firmware TEXT, adapter_revision TEXT
);
CREATE TABLE local_spool (
  id TEXT PRIMARY KEY, material TEXT NOT NULL, color TEXT NOT NULL,
  archived INTEGER NOT NULL DEFAULT 0 CHECK (archived IN (0,1))
);
CREATE TABLE local_job (
  id TEXT PRIMARY KEY, name TEXT NOT NULL, created_utc TEXT NOT NULL,
  purpose TEXT NOT NULL DEFAULT 'personal' CHECK (purpose='personal')
);
CREATE TABLE local_plate (
  id TEXT PRIMARY KEY, job_id TEXT NOT NULL REFERENCES local_job(id),
  printer_id TEXT REFERENCES local_printer(id),
  slice_sha256 TEXT NOT NULL CHECK(length(slice_sha256)=64 AND slice_sha256 NOT GLOB '*[^0-9a-f]*'),
  estimated_seconds INTEGER CHECK(estimated_seconds>=0),
  queue_position INTEGER CHECK(queue_position>=0)
);
CREATE TABLE local_attempt (
  id TEXT PRIMARY KEY, plate_id TEXT NOT NULL REFERENCES local_plate(id),
  printer_id TEXT NOT NULL REFERENCES local_printer(id),
  slice_sha256 TEXT NOT NULL CHECK(length(slice_sha256)=64 AND slice_sha256 NOT GLOB '*[^0-9a-f]*'),
  authority TEXT NOT NULL CHECK(authority='local'),
  status TEXT NOT NULL CHECK(status IN ('active','uncertain','needs_inspection','accepted','rejected')),
  started_utc TEXT NOT NULL
);
CREATE UNIQUE INDEX active_attempt_per_plate ON local_attempt(plate_id)
  WHERE status IN ('active','uncertain','needs_inspection');
CREATE UNIQUE INDEX physical_attempt_per_printer ON local_attempt(printer_id)
  WHERE status IN ('active','uncertain');
CREATE TABLE attempt_tool_binding (
  attempt_id TEXT NOT NULL REFERENCES local_attempt(id), tool INTEGER NOT NULL CHECK(tool BETWEEN 0 AND 15),
  spool_id TEXT NOT NULL REFERENCES local_spool(id), estimated_mg INTEGER NOT NULL CHECK(estimated_mg>=0 AND typeof(estimated_mg)='integer'),
  PRIMARY KEY(attempt_id,tool), UNIQUE(attempt_id,tool,spool_id)
);
CREATE TABLE terminal_review (
  attempt_id TEXT PRIMARY KEY REFERENCES local_attempt(id),
  outcome TEXT NOT NULL CHECK(outcome IN ('finished','failed','cancelled')),
  reviewed_utc TEXT NOT NULL, canonical_review_sha256 TEXT NOT NULL
    CHECK(length(canonical_review_sha256)=64 AND canonical_review_sha256 NOT GLOB '*[^0-9a-f]*')
);
CREATE TABLE stock_adjustment (
  id TEXT PRIMARY KEY, spool_id TEXT NOT NULL REFERENCES local_spool(id),
  kind TEXT NOT NULL CHECK(kind IN ('addition','refill','correction')),
  delta_mg INTEGER NOT NULL CHECK(typeof(delta_mg)='integer' AND delta_mg<>0),
  CHECK(kind='correction' OR delta_mg>0),
  recorded_utc TEXT NOT NULL, note TEXT NOT NULL
);
CREATE TABLE attempt_consumption (
  attempt_id TEXT NOT NULL REFERENCES terminal_review(attempt_id),
  tool INTEGER NOT NULL, spool_id TEXT NOT NULL,
  used_mg INTEGER NOT NULL CHECK(used_mg>=0 AND typeof(used_mg)='integer'),
  basis TEXT NOT NULL CHECK(basis IN ('actual','estimate')),
  PRIMARY KEY(attempt_id,tool),
  FOREIGN KEY(attempt_id,tool,spool_id) REFERENCES attempt_tool_binding(attempt_id,tool,spool_id)
);
CREATE VIEW local_spool_balance AS
  SELECT s.id,s.material,s.color,s.archived,
    COALESCE((SELECT SUM(a.delta_mg) FROM stock_adjustment a WHERE a.spool_id=s.id),0) -
    COALESCE((SELECT SUM(c.used_mg) FROM attempt_consumption c WHERE c.spool_id=s.id),0) AS remaining_mg
  FROM local_spool s;
CREATE TABLE inspection_review (
  attempt_id TEXT PRIMARY KEY REFERENCES terminal_review(attempt_id),
  decision TEXT NOT NULL CHECK(decision IN ('accepted','rejected')),
  reviewed_utc TEXT NOT NULL, note TEXT
);
CREATE TABLE local_maintenance (
  id TEXT PRIMARY KEY, printer_id TEXT NOT NULL REFERENCES local_printer(id),
  recorded_utc TEXT NOT NULL, category TEXT NOT NULL, note TEXT NOT NULL
);
-- Transaction service must validate nonnegative balance, active status, replay hash,
-- full tool coverage, failure basis, archived mappings and exact slice/authority,
-- update status with terminal + all consumption rows, and roll back on errors.
-- No database triggers dispatch, auto-complete, infer usage, clear plates or sync.
-- The draft does not itself enforce immutability or all transaction invariants;
-- implement guards and test transaction service before activation.
COMMIT;

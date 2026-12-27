-- E6 disposable prototype schema; not a production migration.
PRAGMA foreign_keys=ON;
BEGIN IMMEDIATE;
PRAGMA application_id=1465012568; -- local prototype sentinel, not an Orca/WREX database
PRAGMA user_version=1;
CREATE TABLE printer (
 id TEXT PRIMARY KEY, label TEXT NOT NULL, slots INTEGER NOT NULL CHECK(slots BETWEEN 1 AND 16),
 clear_confirmed INTEGER NOT NULL DEFAULT 0 CHECK(clear_confirmed IN (0,1))
);
CREATE TABLE spool (
 id TEXT PRIMARY KEY, material TEXT NOT NULL, color TEXT NOT NULL
);
CREATE TABLE adjustment (
 id TEXT PRIMARY KEY, spool_id TEXT NOT NULL REFERENCES spool(id),
 kind TEXT NOT NULL CHECK(kind IN ('addition','refill','correction')),
 delta_mg INTEGER NOT NULL CHECK(typeof(delta_mg)='integer' AND delta_mg<>0),
 note TEXT NOT NULL,
 created_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
 CHECK(kind='correction' OR delta_mg>0)
);
CREATE TABLE job (
 id TEXT PRIMARY KEY, name TEXT NOT NULL, slice_hash TEXT NOT NULL CHECK(length(slice_hash)=64),
 estimated_seconds INTEGER NOT NULL CHECK(typeof(estimated_seconds)='integer' AND estimated_seconds>=0),
 reviewed_manifest TEXT NOT NULL, created_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);
CREATE TABLE plate (
 id TEXT PRIMARY KEY, job_id TEXT NOT NULL REFERENCES job(id), ordinal INTEGER NOT NULL CHECK(ordinal>=1),
 printer_id TEXT REFERENCES printer(id),
 status TEXT NOT NULL CHECK(status IN ('queued','assigned','active','uncertain','needs_inspection','accepted','rejected')),
 UNIQUE(job_id,ordinal)
);
CREATE TABLE planned_tool (
 job_id TEXT NOT NULL REFERENCES job(id), tool INTEGER NOT NULL CHECK(tool BETWEEN 0 AND 15),
 material TEXT NOT NULL, color TEXT NOT NULL, estimate_mg INTEGER NOT NULL CHECK(typeof(estimate_mg)='integer' AND estimate_mg>=0),
 PRIMARY KEY(job_id,tool)
);
CREATE TABLE attempt (
 id TEXT PRIMARY KEY, plate_id TEXT NOT NULL REFERENCES plate(id), printer_id TEXT NOT NULL REFERENCES printer(id),
 slice_hash TEXT NOT NULL CHECK(length(slice_hash)=64), authority TEXT NOT NULL CHECK(authority='local'),
 status TEXT NOT NULL CHECK(status IN ('active','uncertain','needs_inspection','accepted','rejected')),
 started_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);
CREATE UNIQUE INDEX one_pending_attempt_per_plate ON attempt(plate_id)
 WHERE status IN ('active','uncertain','needs_inspection');
CREATE UNIQUE INDEX one_pending_attempt_per_printer ON attempt(printer_id)
 WHERE status IN ('active','uncertain','needs_inspection');
CREATE TABLE binding (
 attempt_id TEXT NOT NULL REFERENCES attempt(id), tool INTEGER NOT NULL CHECK(tool BETWEEN 0 AND 15),
 spool_id TEXT NOT NULL REFERENCES spool(id),
 estimated_mg INTEGER NOT NULL CHECK(typeof(estimated_mg)='integer' AND estimated_mg>=0),
 PRIMARY KEY(attempt_id,tool), UNIQUE(attempt_id,spool_id), UNIQUE(attempt_id,tool,spool_id)
);
CREATE TABLE terminal (
 attempt_id TEXT PRIMARY KEY REFERENCES attempt(id),
 outcome TEXT NOT NULL CHECK(outcome IN ('finished','failed','cancelled')),
 elapsed_seconds INTEGER CHECK(elapsed_seconds IS NULL OR (typeof(elapsed_seconds)='integer' AND elapsed_seconds>=0)),
 canonical_hash TEXT NOT NULL CHECK(length(canonical_hash)=64), reviewed_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);
CREATE TABLE consumption (
 attempt_id TEXT NOT NULL REFERENCES terminal(attempt_id), tool INTEGER NOT NULL, spool_id TEXT NOT NULL,
 used_mg INTEGER NOT NULL CHECK(typeof(used_mg)='integer' AND used_mg>=0),
 basis TEXT NOT NULL CHECK(basis IN ('actual','estimate')),
 PRIMARY KEY(attempt_id,tool),
 FOREIGN KEY(attempt_id,tool,spool_id) REFERENCES binding(attempt_id,tool,spool_id)
);
CREATE VIEW balance AS SELECT s.id,s.material,s.color,
 COALESCE((SELECT SUM(a.delta_mg) FROM adjustment a WHERE a.spool_id=s.id),0)
 - COALESCE((SELECT SUM(c.used_mg) FROM consumption c WHERE c.spool_id=s.id),0) AS remaining_mg
 FROM spool s;
CREATE TABLE inspection (
 attempt_id TEXT PRIMARY KEY REFERENCES terminal(attempt_id),
 decision TEXT NOT NULL CHECK(decision IN ('accepted','rejected')), note TEXT NOT NULL,
 reviewed_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);
CREATE TABLE maintenance (
 id TEXT PRIMARY KEY, printer_id TEXT NOT NULL REFERENCES printer(id),
 category TEXT NOT NULL, note TEXT NOT NULL, recorded_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);
-- Immutable evidence/ledger rows; mutations must occur only in the transaction service.
CREATE TRIGGER no_adjustment_update BEFORE UPDATE ON adjustment BEGIN SELECT RAISE(ABORT,'immutable adjustment'); END;
CREATE TRIGGER no_adjustment_delete BEFORE DELETE ON adjustment BEGIN SELECT RAISE(ABORT,'immutable adjustment'); END;
CREATE TRIGGER no_consumption_update BEFORE UPDATE ON consumption BEGIN SELECT RAISE(ABORT,'immutable consumption'); END;
CREATE TRIGGER no_consumption_delete BEFORE DELETE ON consumption BEGIN SELECT RAISE(ABORT,'immutable consumption'); END;
CREATE TRIGGER no_binding_update BEFORE UPDATE ON binding BEGIN SELECT RAISE(ABORT,'immutable binding'); END;
CREATE TRIGGER no_binding_delete BEFORE DELETE ON binding BEGIN SELECT RAISE(ABORT,'immutable binding'); END;
CREATE TRIGGER no_terminal_update BEFORE UPDATE ON terminal BEGIN SELECT RAISE(ABORT,'immutable terminal'); END;
CREATE TRIGGER no_terminal_delete BEFORE DELETE ON terminal BEGIN SELECT RAISE(ABORT,'immutable terminal'); END;
CREATE TRIGGER no_inspection_update BEFORE UPDATE ON inspection BEGIN SELECT RAISE(ABORT,'immutable inspection'); END;
CREATE TRIGGER no_inspection_delete BEFORE DELETE ON inspection BEGIN SELECT RAISE(ABORT,'immutable inspection'); END;
COMMIT;

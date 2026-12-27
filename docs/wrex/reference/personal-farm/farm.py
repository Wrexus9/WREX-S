"""Disposable E6 manual-bookkeeping prototype. Not imported by WREX-S or WREX-C.

Python standard library only. Callers supply an explicit test database;
no discovery, networking, printer commands, file transfers, or real data.
"""
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import re
import sqlite3

APP_ID = 1465012568
VERSION = 1
MAX_MG = 1_000_000_000
MAX_SECONDS = 10_000_000


class FarmError(ValueError):
    """A fixed, user-reviewable bookkeeping failure."""


def require(condition, code):
    if not condition:
        raise FarmError(code)


def ident(value):
    require(isinstance(value, str) and re.fullmatch(r"[A-Za-z0-9_-]{1,80}", value), "invalid_id")
    return value


def label(value, *, limit=160):
    require(isinstance(value, str) and 0 < len(value.strip()) <= limit and
            not any(ord(c) < 32 or ord(c) == 127 for c in value), "invalid_text")
    return value.strip()


def amount(value, minimum=0, maximum=MAX_MG):
    require(type(value) is int and minimum <= value <= maximum, "invalid_amount")
    return value


def digest(value):
    require(isinstance(value, str) and re.fullmatch(r"[a-f0-9]{64}", value), "invalid_slice_identity")
    return value


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False)


class Farm:
    """Explicit single SQLite database and bounded writer transactions.

    This class is a prototype transaction oracle, not a security boundary.
    It does not implement backup, migration, network or physical ownership.
    """

    def __init__(self, connection):
        require(not connection.in_transaction, "open_transaction")
        self.db = connection
        self.db.isolation_level = None
        self.db.row_factory = sqlite3.Row
        self.db.execute("PRAGMA foreign_keys=ON")
        self.db.execute("PRAGMA busy_timeout=3000")
        app = self.db.execute("PRAGMA application_id").fetchone()[0]
        version = self.db.execute("PRAGMA user_version").fetchone()[0]
        if app == 0 and version == 0:
            require(not self.db.execute("SELECT name FROM sqlite_master LIMIT 1").fetchone(),
                    "foreign_database")
            self.db.executescript(Path(__file__).with_name("schema.sql").read_text(encoding="utf-8"))
        else:
            require(app == APP_ID and version == VERSION, "foreign_database_or_version")
        require(self.db.execute("PRAGMA foreign_keys").fetchone()[0] == 1, "foreign_keys_disabled")

    @contextmanager
    def transaction(self):
        self.db.execute("BEGIN IMMEDIATE")
        try:
            yield
            self.db.commit()
        except BaseException:
            if self.db.in_transaction:
                self.db.rollback()
            raise

    def one(self, sql, args=(), *, code="not_found"):
        row = self.db.execute(sql, args).fetchone()
        require(row is not None, code)
        return row

    def create_printer(self, printer_id, name, slots):
        with self.transaction():
            self.db.execute("INSERT INTO printer(id,label,slots) VALUES (?,?,?)",
                            (ident(printer_id), label(name), amount(slots, 1, 16)))

    def _adjust(self, event_id, spool_id, kind, delta_mg, note):
        # Must be called inside a transaction; stable event ID carried by UI.
        ident(event_id); ident(spool_id)
        require(kind in ("addition", "refill", "correction"), "invalid_adjustment")
        amount(delta_mg, -MAX_MG, MAX_MG)
        require(delta_mg != 0 and (kind == "correction" or delta_mg > 0), "invalid_adjustment")
        note = label(note, limit=500)
        existing = self.db.execute(
            "SELECT spool_id,kind,delta_mg,note FROM adjustment WHERE id=?", (event_id,)).fetchone()
        if existing:
            require(tuple(existing) == (spool_id,kind,delta_mg,note), "conflicting_replay")
            return False
        remaining = self.one("SELECT remaining_mg FROM balance WHERE id=?", (spool_id,))[0]
        require(0 <= remaining + delta_mg <= MAX_MG, "stock_review_required")
        self.db.execute("INSERT INTO adjustment(id,spool_id,kind,delta_mg,note) VALUES(?,?,?,?,?)",
                        (event_id, spool_id, kind, delta_mg, note))
        return True

    def create_spool(self, spool_id, material, color, event_id, initial_mg):
        """Spool and measured/estimated opening amount in one atomic step."""
        spool_id = ident(spool_id)
        material, color = label(material).casefold(), label(color).casefold()
        amount(initial_mg, 1)
        with self.transaction():
            existing = self.db.execute("SELECT material,color FROM spool WHERE id=?", (spool_id,)).fetchone()
            if existing:
                require(tuple(existing) == (material,color), "conflicting_replay")
                opening = self.one("SELECT id,delta_mg FROM adjustment WHERE spool_id=? AND kind='addition'",
                                   (spool_id,), code="conflicting_replay")
                require(tuple(opening) == (event_id,initial_mg), "conflicting_replay")
                return False
            self.db.execute("INSERT INTO spool VALUES(?,?,?)", (spool_id,material,color))
            require(self._adjust(event_id,spool_id,"addition",initial_mg,"opening stock"), "conflicting_replay")
            return True

    def adjust_stock(self, event_id, spool_id, kind, delta_mg, note):
        require(kind in ("refill","correction"), "invalid_adjustment")
        with self.transaction():
            return self._adjust(event_id,spool_id,kind,delta_mg,note)

    def catalog(self):
        """Derived inventory, never an independently maintained catalog."""
        return [dict(r) for r in self.db.execute(
            "SELECT material,color,SUM(remaining_mg) AS remaining_mg,COUNT(*) AS spool_count "
            "FROM balance GROUP BY material,color ORDER BY material,color")]

    def spool_balance(self, spool_id):
        return self.one("SELECT remaining_mg FROM balance WHERE id=?", (spool_id,))[0]

    def queue_reviewed_job(self, job_id, name, manifest, plate_ids, *, confirmed):
        """File-first handoff of reviewed metadata; never parses or dispatches G-code.

        Stable reviewed artifact digest represents exact slice bytes. Caller
        must validate bytes and import settings before passing this contract.
        """
        ident(job_id); name = label(name)
        require(confirmed is True and type(manifest) is dict and
                set(manifest) == {"slice_hash","estimated_seconds","tools"}, "review_required")
        digest(manifest["slice_hash"])
        amount(manifest["estimated_seconds"], 0, MAX_SECONDS)
        require(type(plate_ids) is list and 1 <= len(plate_ids) <= 100, "invalid_plate_count")
        ids = [ident(p) for p in plate_ids]
        require(len(set(ids)) == len(ids), "duplicate_plate")
        require(type(manifest["tools"]) is list and 1 <= len(manifest["tools"]) <= 16, "invalid_tools")
        tools=[]
        for tool in manifest["tools"]:
            require(type(tool) is dict and set(tool)=={"tool","material","color","estimate_mg"}, "invalid_tools")
            tools.append(dict(tool=amount(tool["tool"],0,15), material=label(tool["material"]).casefold(),
                              color=label(tool["color"]).casefold(),estimate_mg=amount(tool["estimate_mg"])))
        tools.sort(key=lambda t:t["tool"])
        require(len({t["tool"] for t in tools})==len(tools), "duplicate_tool")
        manifest = dict(slice_hash=manifest["slice_hash"],estimated_seconds=manifest["estimated_seconds"],tools=tools)
        encoded = canonical(manifest)
        with self.transaction():
            existing = self.db.execute("SELECT name,reviewed_manifest FROM job WHERE id=?", (job_id,)).fetchone()
            if existing:
                plates=[r[0] for r in self.db.execute("SELECT id FROM plate WHERE job_id=? ORDER BY ordinal",(job_id,))]
                require(tuple(existing)==(name,encoded) and plates==ids, "conflicting_replay")
                return False
            self.db.execute("INSERT INTO job(id,name,slice_hash,estimated_seconds,reviewed_manifest) VALUES(?,?,?,?,?)",
                            (job_id,name,manifest["slice_hash"],manifest["estimated_seconds"],encoded))
            for i, pid in enumerate(ids,1):
                self.db.execute("INSERT INTO plate(id,job_id,ordinal,status) VALUES(?,?,?,'queued')",(pid,job_id,i))
            for t in tools:
                self.db.execute("INSERT INTO planned_tool VALUES(?,?,?,?,?)",
                                (job_id,t["tool"],t["material"],t["color"],t["estimate_mg"]))
            return True

    def queue(self):
        return [dict(r) for r in self.db.execute(
            "SELECT p.id,p.status,p.printer_id,j.name,j.estimated_seconds,p.ordinal "
            "FROM plate p JOIN job j ON j.id=p.job_id ORDER BY p.rowid")]

    def assign(self, plate_id, printer_id, *, geometry_confirmed):
        require(geometry_confirmed is True, "geometry_review_required")
        with self.transaction():
            plate = self.one("SELECT * FROM plate WHERE id=?", (plate_id,))
            printer = self.one("SELECT * FROM printer WHERE id=?", (printer_id,))
            require(plate["status"] in ("queued","assigned"), "plate_unavailable")
            highest = self.one("SELECT MAX(tool) FROM planned_tool WHERE job_id=?",(plate["job_id"],))[0]
            require(highest is not None and highest < printer["slots"], "tool_capacity")
            self.db.execute("UPDATE plate SET printer_id=?,status='assigned' WHERE id=?", (printer_id,plate_id))

    def confirm_clear(self, printer_id, *, confirmed):
        require(confirmed is True, "clearance_review_required")
        with self.transaction():
            self.one("SELECT id FROM printer WHERE id=?", (printer_id,))
            pending = self.db.execute("SELECT id FROM attempt WHERE printer_id=? AND status IN "
                                      "('active','uncertain','needs_inspection')",(printer_id,)).fetchone()
            require(not pending,"inspection_or_print_pending")
            self.db.execute("UPDATE printer SET clear_confirmed=1 WHERE id=?", (printer_id,))

    def record_manual_start(self, attempt_id, plate_id, slice_hash, mapping, *, confirmed, authority):
        """Record an operator-confirmed physical start; never start hardware."""
        require(confirmed is True and authority=="local", "local_review_required")
        ident(attempt_id); digest(slice_hash)
        require(type(mapping) is dict and all(type(t) is int for t in mapping), "invalid_mapping")
        with self.transaction():
            plate = self.one("SELECT * FROM plate WHERE id=?", (plate_id,))
            require(plate["status"]=="assigned", "plate_unavailable")
            printer = self.one("SELECT * FROM printer WHERE id=?", (plate["printer_id"],))
            require(printer["clear_confirmed"]==1, "clearance_review_required")
            job = self.one("SELECT slice_hash FROM job WHERE id=?", (plate["job_id"],))
            require(job[0]==slice_hash, "slice_mismatch")
            plans = list(self.db.execute("SELECT * FROM planned_tool WHERE job_id=? ORDER BY tool",(plate["job_id"],)))
            require(set(mapping)=={p["tool"] for p in plans}, "invalid_mapping")
            mapped_ids=[ident(mapping[p["tool"]]) for p in plans]
            require(len(set(mapped_ids))==len(mapped_ids), "duplicate_spool")
            for p, sid in zip(plans,mapped_ids):
                stock=self.one("SELECT material,color,remaining_mg FROM balance WHERE id=?",(sid,))
                require((stock["material"],stock["color"])==(p["material"],p["color"]), "material_mismatch")
                require(stock["remaining_mg"]>=p["estimate_mg"], "stock_review_required")
                busy=self.db.execute("SELECT b.spool_id FROM binding b JOIN attempt a ON a.id=b.attempt_id "
                                     "WHERE b.spool_id=? AND a.status IN ('active','uncertain')",(sid,)).fetchone()
                require(not busy,"spool_in_use")
            self.db.execute("INSERT INTO attempt(id,plate_id,printer_id,slice_hash,authority,status) "
                            "VALUES(?,?,?,?,'local','active')",(attempt_id,plate_id,plate["printer_id"],slice_hash))
            for p,sid in zip(plans,mapped_ids):
                self.db.execute("INSERT INTO binding VALUES(?,?,?,?)",(attempt_id,p["tool"],sid,p["estimate_mg"]))
            self.db.execute("UPDATE plate SET status='active' WHERE id=?",(plate_id,))
            self.db.execute("UPDATE printer SET clear_confirmed=0 WHERE id=?",(plate["printer_id"],))

    def mark_uncertain(self, attempt_id):
        with self.transaction():
            a=self.one("SELECT * FROM attempt WHERE id=?",(attempt_id,))
            require(a["status"] in ("active","uncertain"),"invalid_state")
            self.db.execute("UPDATE attempt SET status='uncertain' WHERE id=?",(attempt_id,))
            self.db.execute("UPDATE plate SET status='uncertain' WHERE id=?",(a["plate_id"],))

    def reconcile(self, attempt_id, outcome, usage, *, confirmed, authority, elapsed_seconds=None):
        """One transaction for reviewed completion and every spool deduction."""
        require(confirmed is True and authority=="local","local_review_required")
        require(outcome in ("finished","failed","cancelled") and type(usage) is dict
                and all(type(t) is int for t in usage),"invalid_review")
        if elapsed_seconds is not None:
            amount(elapsed_seconds,0,MAX_SECONDS)
        with self.transaction():
            a=self.one("SELECT * FROM attempt WHERE id=?",(attempt_id,))
            require(a["authority"]=="local","wrong_authority")
            bindings=list(self.db.execute("SELECT * FROM binding WHERE attempt_id=? ORDER BY tool",(attempt_id,)))
            require(set(usage)=={b["tool"] for b in bindings} and bool(bindings),"invalid_usage")
            normalized=[]
            for b in bindings:
                u=usage[b["tool"]]
                require(type(u) is dict and set(u)=={"mg","basis"} and u["basis"] in ("actual","estimate"),"invalid_usage")
                mg=amount(u["mg"])
                require(u["basis"]!="estimate" or (outcome=="finished" and mg==b["estimated_mg"]),"invalid_estimate")
                normalized.append((b["tool"],b["spool_id"],mg,u["basis"]))
            key=hashlib.sha256(canonical([outcome,elapsed_seconds,normalized]).encode()).hexdigest()
            previous=self.db.execute("SELECT canonical_hash FROM terminal WHERE attempt_id=?",(attempt_id,)).fetchone()
            if previous:
                require(previous[0]==key,"conflicting_replay")
                return False
            require(a["status"] in ("active","uncertain"),"invalid_state")
            for _,sid,mg,_ in normalized:
                require(self.spool_balance(sid)>=mg,"stock_review_required")
            self.db.execute("INSERT INTO terminal(attempt_id,outcome,elapsed_seconds,canonical_hash) VALUES(?,?,?,?)",
                            (attempt_id,outcome,elapsed_seconds,key))
            for tool,sid,mg,basis in normalized:
                self.db.execute("INSERT INTO consumption VALUES(?,?,?,?,?)",(attempt_id,tool,sid,mg,basis))
            self.db.execute("UPDATE attempt SET status='needs_inspection' WHERE id=?",(attempt_id,))
            self.db.execute("UPDATE plate SET status='needs_inspection' WHERE id=?",(a["plate_id"],))
            return True

    def inspect(self, attempt_id, decision, *, confirmed, note="reviewed"):
        require(confirmed is True and decision in ("accepted","rejected"),"inspection_review_required")
        note=label(note,limit=500)
        with self.transaction():
            a=self.one("SELECT * FROM attempt WHERE id=?",(attempt_id,))
            existing=self.db.execute("SELECT decision,note FROM inspection WHERE attempt_id=?",(attempt_id,)).fetchone()
            if existing:
                require(tuple(existing)==(decision,note),"conflicting_replay")
                return False
            require(a["status"]=="needs_inspection","invalid_state")
            self.db.execute("INSERT INTO inspection(attempt_id,decision,note) VALUES(?,?,?)",(attempt_id,decision,note))
            self.db.execute("UPDATE attempt SET status=? WHERE id=?",(decision,attempt_id))
            self.db.execute("UPDATE plate SET status=? WHERE id=?",(decision,a["plate_id"]))
            return True

    def requeue_rejected(self, plate_id, *, confirmed):
        require(confirmed is True,"review_required")
        with self.transaction():
            p=self.one("SELECT status FROM plate WHERE id=?",(plate_id,))
            require(p[0]=="rejected","invalid_state")
            self.db.execute("UPDATE plate SET status='queued',printer_id=NULL WHERE id=?",(plate_id,))

    def record_maintenance(self,event_id,printer_id,category,note):
        with self.transaction():
            self.db.execute("INSERT INTO maintenance(id,printer_id,category,note) VALUES(?,?,?,?)",
                            (ident(event_id),ident(printer_id),label(category),label(note,limit=500)))

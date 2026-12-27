# E6 standalone personal-farm SQLite prototype

2026-12-26. Source-only developer candidate on a separate branch. The
WREX-C/hosted WREX checkout could not be accessed, so this advances the
previous E4/E6 contract as a **disposable transaction prototype**, not
production code and not a port of the existing WREX database. The native
slicer has no imports, UI, service or auto-run changes. WREX-S will not
require this Python prototype or WREX-C for local slicing.

## First usable storage workflow to validate

1. Create a manually named printer record and enter supported slot count.
   This is local bookkeeping, not physical capability verification.
2. Add one spool and its opening filament amount in a single transaction.
   Material/color catalog is derived from remaining balances; refill an
   existing spool or add a reviewed correction instead of duplicating a
   spool or maintaining another catalog. All mass in integer milligrams.
3. Review slice metadata (exact SHA-256, whole-plate time, material/color
   and estimated usage per tool, including tower). Pass this reviewed
   manifest to the queue service. Identical plates get individual stable
   IDs; no part counts, commerce, pricing or automatic file upload.
4. Select a printer and explicitly review geometry; reject insufficient
   tool capacity. Validate actual exported bytes externally before using
   the digest. The prototype does not open, parse or move the uploaded
   3MF/G-code. No estimate is inferred from filename/geometry alone.
5. Confirm platform clearance and record a manual start with exact slice
   identity and explicit material/color/spool mapping. This is an
   accounting record, **not** a printer command. No dispatch capability.
   A spool cannot be bound to two active/uncertain attempts.
6. Record terminal outcome with explicit actual usage or matching
   estimated usage on success. Failed/cancelled prints require actual
   reviewed usage, including explicit zero. A single SQLite IMMEDIATE
   transaction commits terminal evidence, every tool debit and state or
   rolls all back. Shortage blocks reconciliation for review.
7. Inspect accepted/rejected parts separately. Inspection never deducts
   stock again. Clearance is a separate explicit confirmation; an active,
   uncertain or pending-inspection attempt prevents new clearance.
   Requeue a rejected plate explicitly without deleting its prior ledger.
8. Record maintenance independently. No orders, accounts, quotes, payments
   or website required. Existing WREX hosted data remains authoritative
   for hosted attempts; explicit local-only authority gate blocks hosted
   debits. No automatic synchronization, cross-install import or migration.

## Files

- schema.sql — fresh test-only schema with a private application ID, schema
  version, normalized jobs/plates, planned tool usage, immutable attempt
  bindings, immutable adjustments/consumption, terminal/inspection
  evidence and material/color catalog projection.
- farm.py — synchronous standard-library transaction service. Caller
  owns explicitly selected disposable SQLite connection; foreign database
  or unsupported version rejected. No directory search or credentials.
- test_farm.py — synthetic unittest suite: repeated events, different
  printer/tool capacity, multi-spool usage, shortfall, injected mid-debit
  failure, replay, inspection, clearance, uncertainty, retry, immutability,
  reopen and two connections, unrelated DB, maintenance.
- A branch-scoped Linux CI workflow runs tests without compiling OrcaSlicer.

Run from repository root:

    python3 -m unittest discover -s docs/wrex/reference/personal-farm -v

The demo is not a complete database authorization or physical-control layer.
A caller bypassing the service can still change other DB fields or create
invalid evidence; SQLite foreign keys/triggers alone do not enforce every
cross-table rule. No migration, backup/restore, cost accounting, platform
auto-clear, spool archive/rollover, reservations, synchronization,
credentials, real concurrency stress, or production fault/power-loss test
is supplied. The two-connection case is sequential replay, not stress
testing. An already-running print with insufficient stock still needs
review; no automatic deduction or negative stock. Delayed/restarted
physical state must be reviewed; manual bookkeeping never starts a device.

Next step after the workspace is accessible: compare this schema and
transaction service to actual WREX Worker/companion inventory, inspection
and queue rules, identify reusable validation fixtures, adapt rather than
maintain duplicate production logic, then design the native farm view.
Keep local SQLite data below the E3 selected root and add an explicit
enablement toggle. Only connect to optional WREX-C after the read-only E4
and cooperative ownership gates pass. Do not merge the earlier E3
candidate without incorporating and validating its credential-audit fix.

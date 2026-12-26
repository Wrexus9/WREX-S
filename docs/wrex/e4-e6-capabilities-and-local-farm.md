# E4.2 / E6 standalone foundation (review candidate, 2026-12-26)

This branch is source-only preparation. It inherits E4.1's private read-only
bridge contract from 0041d52. E3 acceptance is still pending. The WREX and
WREX-C working environment was unavailable, so this does not modify, copy or
claim compatibility with their production runtime. The reference simulator
is a test oracle, not a new transport, production policy or database adapter.

## Capability detection (E4)

A capability has three independent dimensions: adapter candidate support,
verification scoped to a physical printer + firmware + adapter revision +
operation, and current operational eligibility. Unknown or mismatched
values are never promoted to supported. Model names from presets or
telemetry, configured slot count, connection success and operator
selection do not constitute physical identity or command grants.

| Capability | K1 Max stock Moonraker | Creator 5 Pro stock LAN |
| --- | --- | --- |
| Status (E4.1) | Existing read adapter | Existing read adapter |
| Transfer, start, pause, resume, cancel | Candidate, separate supervised tests | Candidate, separate supervised tests |
| Camera | Unverified K1 Max feed | Candidate; existing single-client limit |
| Dedicated multi-tool | Unverified/not enabled in this single-nozzle path | Candidate; validate actual tool/slot map |
| Inventory reconciliation | Remains existing WREX authority when hosted | Remains existing WREX authority when hosted |

Adapter candidates are not declarations of compatibility. The pilot
permits status only after supervised verification and fresh reachable
observation. Initial verification itself uses the narrower explicit
E4.1 read-only pilot, not permission inferred from the model. Future
native view renders unsupported or unverified controls disabled, with a
reason; never automatically switch providers or use cloud, root or Z-Mod.
Firmware changes, adapter updates, altered physical identity/slot map,
connection loss and expired provider-specific verification invalidate
relevant runtime eligibility; require explicit re-verification.

Versioned provider projection: stable provider identifier; physical
binding ID (opaque local ID, not IP, serial, machine preset, WREX printer
ID or child session); firmware/adapter revisions; per-feature evidence
and last successful observation. Use existing LocalMonitor snapshots
for telemetry and existing server grants for writes. Camera is separate
from command eligibility. No sensitive serial or credentials in logs.

## Connection ownership (E4.2 gate)

Use one cooperative connection owner for a physical printer, shared by
the WREX-C desktop, WREX-S child bridge and any later dispatch worker.
The owner must be the process that actually performs device calls.
All controllable aliases of that printer map to one explicitly verified
binding; if physical identity cannot be established, stay read-only
with manual handoff. A LAN IP may change and a profile ID is not unique
physical identity. No auto-discovery/probing unknown devices.

For first Windows implementation, use a per-user cooperative process
lock with OS-released ownership and a durable, separate recovery journal
shared across WREX-C and WREX-S roots (not under an arbitrary portable
root). Validate ACL, canonical scope, identity mapping, crash recovery,
concurrent opens and different-user behavior. Restrict to one Windows
user/machine initially: OS lock cannot exclude stock/vendored apps, other
PCs or unmodified legacy WREX-C. Until both components cooperate, stop
legacy controller and keep the E4.1 status pilot read-only. Don't claim
cross-machine locking or safety from a malicious process.

- Claim after explicit handoff, verified identity and acquired OS lock.
  Create fresh owner-session and monotonically increasing generation.
- Before a future write, require existing capability-specific operator
  opt-in/grant, verified job and slot mapping, fresh physical state,
  matching generation and no unresolved operation. Persist pending
  operation ID **before** a device call. Acknowledge transfer and start
  separately. The reference only simulates a journal transition.
- Drain outstanding reads/commands prior to release. Active/uncertain
  jobs block ordinary handoff unless handled by existing reviewed policy.
- Lost process/socket, timeout, changed address and stale replies never
  imply success or safe reacquisition. OS unlock is not a new grant.
  Record recovery-required durably; on restart, explicit physical review
  via existing WREX resolution flow before fresh claim. No auto retry.
- Status snapshots from a prior session cannot mutate the new session.
  Make telemetry offline on failure rather than using stale values.
- One inventory authority per attempt: either local or hosted; never both.
  Physical control ownership and ledger authority are distinct.

## Standalone personal farm (E6)

Local-first opt-in farm module, in independent WREX-S selected data root.
No WREX account, Internet, website, customer, quote or payment required.
A normal unconfigured slicer is unchanged. Proposed DB: SQLite with
transactional migrations, foreign keys enabled per connection, reliable
bounded writer and explicit backup/export/restore. Store only local
records, no LAN or cloud credentials. Never use stock Orca data or scan
existing website data. Use immutable stable UUIDs in runtime (fixture
labels are synthetic). No LAN server or printer calls in the store.
Local store is not automatically merged or mirrored with hosted WREX.

The schema draft in reference/personal-farm-v1.sql is unexecuted and
non-runtime; review against actual WREX data types and lifecycle before
implementation. SQLite version/locking/transactions and migrations
require real tests. Use existing WREX internal print concepts:
- Whole plate = production unit, no individual part count required.
  Job has name, personal/business-internal purpose if later enabled;
  this first personal store does not enable commerce.
- Slice artifact binding by exact SHA-256, validated whole-plate time and
  per-tool material estimates (include prime tower; no silent defaults).
- Queue assignment to explicitly selected printer, geometry/slot capacity
  review. Start remains a separate authorized action or supervised manual
  bookkeeping; imported slice is not start authorization.
- Snapshot physical spool IDs per tool at attempt start. Estimate in
  integer milligrams; explicit actual grams converted with checked rounding.
  Do not infer physical consumption from progress or total slice metadata.
- Master spool inventory from additions/refills, explicit corrections,
  and immutable attempt consumption events. Derive catalog availability by
  material/color from eligible remaining stock, not a second manual list.
  Include maintenance/repair notes and elapsed time; cost reporting is
  optional and pricing stays out of first personal module.
- Completion transaction: check local authority, exact attempt, reviewed
  usage for every mapped tool and nonnegative resulting stock. All debits
  and terminal event commit together or none. Exact replay no-op; changed
  replay conflict. Distinguish actual vs estimate; zero explicitly supplied
  means no deduction, failed/partial print requires explicit usage. If
  insufficient stock, block reconciliation for review/correction, not
  irreversible negative or partial deductions. Inspection is separate
  and never deducts again. Clear/build-platform policy retains separate
  operator review; further auto-clear only after existing rules validated.
- An abandoned/uncertain attempt remains visible, never auto completes.
  Hosted attempt remains owned by existing WREX server; no local debits.
  Do not export a local attempt as a hosted order or synchronize without
  later explicit reviewed migration/idempotency policy.

Scope rollout: manual bookkeeping with a disposable local DB first;
then verified read-only observation; then existing controller grants
and confirmed completions. WREX-C remains optional add-on. Only after
reviewing existing WREX and WREX-C source reuse actual business rules,
module settings, ledger and inspection semantics. Do not implement
parallel production logic based solely on this draft.

## What was actually verified

22 synthetic assertions passed against the small pure-JS reference
simulator in an isolated JavaScript runtime (no physical devices,
accounts, DB, current app state or WREX endpoints). It models capability
gates, ownership generation and unresolved operations, immutable
multicolor binding, authority isolation, stock debit replay, conflict and
shortage, explicit failed-print usage, and inspection. This is not a
production implementation or a WREX/WREX-C regression run. OS lock,
database DDL, concurrency, crash durability, native integration and actual
hardware remain untested. No Windows build started for this branch.

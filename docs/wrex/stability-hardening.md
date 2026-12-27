# WREX-S stability hardening preparation

2026-12-26. Separate source-only branch based on the previously tested
E6 disposable personal-farm prototype at 6555f15. E3 acceptance and native
integration are independent. No slicer files, production WREX or WREX-C
runtime files, Windows build workflow, printer configuration, credentials,
or user data are modified. These are reference models/tests for later
integration, not production feature implementations.

## 1. Connection failure tests (E4)

`reference/connection-observation-reference.mjs` models normalized
observation events, the session-generation and request-ID fences,
bounded operation deadlines, stale result clearing and explicit handoff.
It is not a reimplementation of the companion's production API or
its actual line-delimited JSON wire transport. Only synthetic snapshots
are accepted here. No printer calls are possible.

`reference/connection-failure.test.mjs` adds 25 scenarios over this
model and the existing E4/E6 contract:
- Disconnect/restart/child exit during read; stale UI data cleared.
- Timeout, malformed/version-mismatched/uncorrelated replies,
  out-of-order and late old-session replies, duplicate replies, and
  explicit reconnect rather than retry/fallback.
- Unresolved transfer or start retains journal operation and blocks
  handoff/new operations; crash recovery requires physical review of the
  exact operation, then fresh ownership generation.
- Second controller blocked by the cooperating ownership contract; a
  model/device alias cannot stand in for a physical binding.
- Reading idle/finished after reconnect does not clear review state or
  consume stock. Explicit reviewed completion debits the unchanged
  multicolor mapping exactly once; changed/hosted authority cannot debit
  the local ledger.

Actual Windows anonymous pipes, child-process lifecycle, schema and
duplicate-key/oversized-frame validation, OS lock/journal durability,
provider-specific LAN behavior and WREX-C desktop/hosted handoff remain
integration test gates. The model's simulated timestamps and lock claims
are not proof of those properties. Reuse the existing WREX-C bridge
fixture and real WREX resolution workflow when implementing the native
client; do not convert these test models into independent control paths.
No status pilot may dispatch, auto-complete or reconcile.

## 2. Local database recovery (E6)

`reference/personal-farm/recovery.py` prototypes an explicit SQLite
online snapshot (including committed WAL changes), not a copy of open
database files. It validates the application ID, exact supported schema
version and objects, integrity, foreign keys and selected stock, plate,
attempt and completion-evidence invariants. A successful backup publishes
a SHA-256/length manifest last. Paths are explicitly supplied and the
destination must be a new directory; incomplete bundles are rejected.
Verify the bundle before making a separate restore candidate.

Restores are intentionally **held for review**, never activated or
installed over the existing database. The new copy has a distinct
application ID which the prototype Farm rejects. For review only, active
attempts become uncertain, pending inspection stays pending, all platform
clearance is invalidated, and old terminal/inspection/consumption evidence
is retained. No stock deduction or automatic retry is inferred from a
restored snapshot. A snapshot can predate more recent physical prints;
compare with current ledger/physical evidence before any future
promotion. There is intentionally no activation/migration/merge API.

`reference/personal-farm/test_recovery.py` adds 16 synthetic tests:
round-trip snapshot, WAL, complete and uncertain multiprint evidence,
held-copy refusal, old-snapshot safety, integrity and manifest corruption,
interruption, foreign/newer version, schema/invariant checks, unexpected
sidecars and no overwrite. Backups contain private local data; keep
explicitly selected storage locations private. Digests detect accidental
changes, not malicious manifests. This is not an adversarial file parser,
encryption system or power-loss durability guarantee. Directory creation
and final manifest publication are coordinated, but platform ACL,
filesystem crash/rename/fsync behavior, locked/large DB cases, actual
multi-process tests and Windows restore paths remain to verify.

Future version migrations: create a verified pre-migration backup before
transactional schema changes, preserve evidence IDs, reject unsupported
versions, test both interrupted and successful migration, and require a
separate explicit reviewed promotion path. Version 1 is the only schema
implemented; there is no invented migration to version 2. Do not add a
second production ledger; reconcile against actual WREX logic first.

## 3. Firmware compatibility tracking (E4 capability evidence)

`reference/firmware-registry-reference.mjs` is a dormant per-physical-
binding registry. It tracks exact reported firmware/build string,
provider/model, adapter version, tool-map revision and per-feature
verification scope/epoch. Explicit supervised pass/fail checks are
append-only evidence. Unknown/mismatched scope does not grant a capability.
A firmware/adapter change invalidates affected printer evidence; rollback
does not silently re-enable the old pass. Changing the tool map invalidates
transfer, start, dedicated multi-tool and reconciliation evidence, not
unrelated status/camera evidence. Disconnection blocks runtime eligibility;
same-context historical evidence can become descriptive again only after
fresh explicit handoff and valid observation. Session generation fences
retired observations. A stale or failed observation is never a grant.
The freshness window is supplied by the caller, not a fixed production
policy. Only the supervised read-only status pilot can be eligible.

`reference/firmware-registry.test.mjs` adds 19 synthetic scenarios,
including exact version matching, unknown versions, rollback, adapter
and slot-map changes, stale replies, scoped negative evidence, and
independent K1 Max/C5P bindings. K1 Max camera remains unverified;
C5P camera single-client limitation remains. No firmware upgrade is
performed, and synthetic firmware labels are not real compatibility
claims. Build a persistent registry only after reviewing actual
WREX-C provider/version fields and approved physical verification
records; do not disable unrelated printers or catalog/inventory data
when a firmware update occurs.

## Verification and integration

The branch-scoped Linux workflow runs the existing reference assertions,
all new Node tests, and existing plus new SQLite tests. No C++ compiler
or Windows build is invoked. Command equivalents from repo root:

    node docs/wrex/reference/contract-reference.test.mjs
    node --test docs/wrex/reference/connection-failure.test.mjs docs/wrex/reference/firmware-registry.test.mjs
    python3 -m unittest discover -s docs/wrex/reference/personal-farm -v

After E3 acceptance, incorporate the separate build-cache pilot into
the next planned native build. Keep this branch separate until the
WREX/WREX-C source and deployment tests can be compared with these
reference results. Existing hosted workflows remain authoritative.

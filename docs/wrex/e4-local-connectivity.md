# E4.1 — optional WREX-C local observation process (developer candidate)

2026-12-26. E3 Windows build #4 is running at `dbdf788`. E4 is prepared
independently. No new native Windows build, live site deployment, or WREX-C
release is required for this source-only work.

## Boundary selected

Keep WREX-C independently maintainable and optional. Use a local child
process with private inherited stdin/stdout pipes for the initial native
WREX-S integration, rather than linking the Python implementation into the
slicer, launching a localhost HTTP server, or reimplementing existing
printer transports in C++. A normal standalone WREX-S install can still
slice and export files without the add-on, WREX website, vendor accounts or
printer network access.

`companion/wrex-connect/local_bridge.py` is an explicit developer entry
point alongside the existing WREX-C code. It calls
`LocalMonitor(LanProfile.create(...))` and its existing narrow endpoint
allowlist. It does not import or start the desktop GUI, start WREX polling,
save pairing data, generate a new credential store, open a port, enable
cameras, or send commands. No change to legacy startup or dispatch code.

## Protocol v1

UTF-8 newline-delimited JSON in both directions; 64 KiB maximum per
complete frame including newline. One request outstanding, no asynchronous
push, no log sharing. Requests have exactly these fields:

```json
{"version":1,"id":1,"op":"hello","args":{}}
```

IDs are strictly increasing positive integers up to 2147483647, scoped to
one child process. Replies contain version, id, ok and either result or a
fixed error code. An invalid or uncorrelatable request may return a null id.
Malformed, oversized, duplicate-key, non-finite or incomplete input frames
terminate the child rather than trying to recover the stream.

| Operation | Arguments | Action |
| --- | --- | --- |
| hello | {} | One handshake; advertises version, supported providers, read-only operations and required handoff |
| open | provider, address, serial, checkCode, operatorHandoffConfirmed | Validate an explicitly entered LAN target; no network I/O; return new random sessionId |
| poll | sessionId | One synchronous fresh LAN telemetry snapshot (existing LocalMonitor v1) |
| close | sessionId | Release observation instance, no contact with printer |
| shutdown | {} | Release instance and exit; EOF also closes instance |

K1 Max uses provider `moonraker`, empty serial and checkCode; C5P uses
`flashforge`, explicitly entered serial and checkCode. Address validation
reuses stock private IPv4 API rules. No printer starts, transfer, pause,
resume, cancel, raw G-code, camera, hosted pairing, inventory or HTTP
passthrough operation exists. Unknown operations and unknown arguments
are rejected. A session ID cannot be reused after close or restart; it is
not authentication, a physical job identifier or a grant.

The transport never logs or echoes the operator-entered configuration,
raw exceptions or request bodies. Projected telemetry may still include
printer-supplied names, material data and filenames, and is not suitable
for automatic upload or public diagnostic sharing. The host must not
record pipe contents, store LAN credentials in command-line arguments or
environment variables, send production credentials through a terminal,
or copy a stock application's credential store. The CLI requires explicit
`--stdio` and non-terminal stdin/stdout. The native launcher must use
private anonymous pipes and a trusted operator-selected installed add-on
path (later packaged with integrity/version verification); no shell or
automatic PATH discovery. A process running as the same user is not
isolated by this protocol.

## Handoff and actual Windows test gates

- Stop the existing WREX-C monitoring/dispatch session and avoid other active
  controller operations for the selected printer before opening a developer
  session. Explicit acknowledgment is required, but it is **not** a lock;
  legacy WREX-C does not cooperate with this protocol yet. Concurrent
  controlling processes remain unsupported. Use one pilot connection only.
- WREX-S native integration is not implemented here. After E3, wire a
  disabled-by-default, local-only connection entry point and private pipe
  client. The host must enforce one child and one outstanding request, validate
  every version/id/session/snapshot, clear the last reading on errors or
  disconnect, and never use the telemetry to infer completion or deduct stock.
- Run on a background worker, not the UI thread. Use a bounded per-operation
  wall deadline (allow for multiple existing 8-second transport reads); on
  timeout or malformed reply terminate the child, mark offline, and require
  explicit reconnection. No automatic retry or fallback to another provider.
  Close/shutdown must wait for pending reads or terminate on deadline.
- First run without printers: handshake, open/close and shutdown, no network.
  Next use one K1 Max or C5P at a time with WREX-C stopped. Verify status,
  elapsed time, progress, nozzle/bed targets, C5P material slots and offline
  clearing. Use a synthetic target for negative connection tests.
- Before enabling control, implement a cooperating ownership/handoff mechanism
  across the legacy and add-on paths, plus physical identity verification.
  Reuse established WREX grants, transfer/start separation, uncertain-outcome
  safeguards and inventory reconciliation; no parallel controller or stock
  ledger. Native credentials, real Windows pipes/DPAPI, LAN hardware,
  provider isolation, cameras and hosted flow remain validation gates.
- Keep E4.2+ transfer and control off until each capability passes supervised
  validation. K1 Max camera remains unverified; C5P camera client limit
  remains; a shared camera service is still only a potential feature.

The protocol is intentionally small and versioned. A future shared service,
native bridge client or alternative add-on transport can change the hosting
mechanism while preserving the reviewed observation interface. This is a
technical process boundary, not a legal conclusion about licensing.

## Companion source provenance

The implementation and tests are in WREX's existing source repository,
revision `013a1ff5802c769286592231e17c6c532dc71e4d`:
`companion/wrex-connect/local_bridge.py` and
`companion/wrex-connect/tests/test_local_bridge.py`. All 160 companion
unit tests passed, including 5 new bridge tests; one test exercised an
actual Python child process over pipes without sending any LAN reads.
The native branch contains documentation and synthetic fixtures only.
No copy of the Python adapter code is added to this slicer fork.
The fixture below was generated from the actual bridge handler (each case
starts a fresh process state, and none contacts a printer).

`fixtures/e4-stdio-v1.json` can be read by future native client tests.
Fixture cases are independent; for each, replay its requests in order and
compare version, id, ok and result/error. Cases do not include session
IDs, real credentials, private IP addresses or physical printer data.

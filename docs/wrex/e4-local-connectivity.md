# E4.1 — optional WREX-C local observation process (developer candidate)

2026-12-26. E3 desktop baseline accepted by owner on `c2bf76c` (Windows
build #5, 3,194 tests). This candidate adds the Windows-only native
observation dialog on top of the E3-based compiler-cache pilot
`e00c58a`. It has not yet passed a Windows native build or LAN test.
No production site deployment or legacy WREX-C application change is needed.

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
- The Windows editor's main drop-down menu near Preferences now contains
  **WREX-C local monitor**. This optional modal developer dialog uses a
  trusted operator-selected WREX-C root, its existing
  `.venv/Scripts/python.exe` and `local_bridge.py --stdio`. It starts no
  process at application launch, reads no stock/application data, and
  persists no entered connection details. No Python adapter is copied into
  the slicer; the user can apply an additive three-module bridge to the
  existing WREX-C 0.2.33 folder (or separate copy). Other platforms continue
  without the developer entry point.
- The host creates inherited stdio pipes with a handle allowlist, no shell
  or PATH resolution, stderr discarded, and a kill-on-close Windows job
  (including the venv redirector's descendants). The worker serializes
  requests with correlated version/ID/session checks and a depth/frame
  limit. Replies have a 40-second deadline, close/shutdown two seconds.
  The small request cap fits the requested empty 64 KiB pipe. Cancellation
  terminates the owned job; no retry or fallback. The view clears while
  refreshing, displays projected values only, and cannot infer job completion
  or deduct stock. It refreshes about every three seconds after a successful
  poll. This is a modal pilot, not the permanent Device dashboard.
- Windows process creation, anonymous pipe behavior, and job-object teardown
  on the user's actual host remain unverified. The worker performs transport
  operations; closing the modal dialog joins the cancelled worker. No process
  spawn or poll runs until explicit operator action.
- First select the prepared WREX-C folder and click **Test bridge offline**:
  hello, synthetic open/close for both providers and shutdown; never poll.
  Next stop standalone WREX-C monitoring and control, select one printer,
  enter its LAN address (plus serial/check code for C5P), acknowledge
  handoff, and click Connect. Verify status,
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
The native client now lives in
`src/slic3r/GUI/WrexLocalMonitor.cpp` and
`src/slic3r/Utils/WrexLocalProtocol.hpp`. Catch2 tests are registered in
`tests/slic3rutils/test_wrex_local_protocol.cpp`. No Python adapter code
is added to this slicer fork. The 0.2.33 ZIP plus the three additive Python
modules and bridge tests passed 137 tests. The native protocol compiled
on Linux with nlohmann/json 3.11.3 and 24 assertions using a lightweight
local test harness; the actual Catch2 suite and Windows wxWidgets/Win32
build must still run in Actions. The checked parser is not a Windows
process test.
The fixture below was generated from the actual bridge handler (each case
starts a fresh process state, and none contacts a printer).

`fixtures/e4-stdio-v1.json` can be read by future native client tests.
Fixture cases are independent; for each, replay its requests in order and
compare version, id, ok and result/error. Cases do not include session
IDs, real credentials, private IP addresses or physical printer data.

## Build and test

Use the manually dispatched WREX-S Windows x64 workflow on the persistent
`wrex/e4-1-native-monitor` branch with `compiler_cache: ccache`. The
first build fills a cold object cache; the next compatible build should
measure warm-cache benefits. All E3 unit, offline slice, isolation and
packaging gates remain. Do not accept any physical control before E4.2
ownership and identity work; do not update stock firmware during this
baseline hardware test.

# Roadmap: Printer Compatibility Lab

**Recorded:** 2026-12-26  
**Status:** Planned — experimental, non-blocking  
**Product direction:** Independent standalone product; optional integrations with relevant WREX products  
**Release priority:** Not a requirement for initial stable WREX / WREX-C / WREX-S release

## Purpose

Provide a reusable virtual printer testing and compatibility development
platform. The initial audience is internal development: onboard more
printer manufacturers and models with less dependence on owning every
device or asking community volunteers to discover initial integration
failures. Physical and community verification remain necessary for hardware
behavior. Eventually make the lab available as a standalone tool for
printer operators, integrators and print farms, subject to demonstrated
value, validation, licensing/security review and an independent release plan.

Do not make core WREX delivery, stable-release acceptance, the native E3+
build chain, or ordinary printing contingent on this project. No placeholder
feature should appear in a normal WREX installation. Research may proceed
opportunistically when it does not displace feature parity and stability.
Create a separate repository, package/versioning, test environment, issue
tracker and release lifecycle when implementation begins. This entry is
planning only: no repository for the standalone product or code is created
at this stage, and no public-release date is committed.

## Independent product and interoperability

The lab must be usable on its own without a WREX website instance, WREX-C,
WREX-S, a vendor cloud account or a physical printer for simulation-only
scenarios. Local-first operation, explicit setup, no automatic network
discovery, no root or firmware modification required on physical printers.
An optional connection to each relevant product is a supported design goal;
none of the products must require the lab for its normal local function.

| Product | Proposed lab integration |
| --- | --- |
| WREX (hosted/self-hosted farm and order management) | Connect explicitly selected isolated test installations to virtual fleets; test queue, transfer/inspection events, time/material tracking, and reconciliation; export reviewed reports without writing to a live ledger. |
| WREX-C | Exercise existing provider adapters against labelled virtual endpoints, versioned observations and simulated connection failures; reuse provider contracts rather than duplicate operational transports. |
| WREX-S | Test slicer output/profile metadata, tool mapping and simulated printer compatibility; hand off reviewed artifacts or reports through an optional versioned interface, no dispatch authorization. |
| Other relevant tools | Optional test-only interoperability as needs are established; Camera Wall could use synthetic/replayed camera streams for preview/reconnect testing if useful, without becoming a confirmed feature or dependency. |

Define explicit versioned adapter/test contracts, local test endpoint
configuration and portable validation evidence formats. Separate simulation
identities, credentials, storage, logs and network reachability from
production. Never let a virtual device masquerade as a physical printer,
count simulated jobs against real stock, or let lab output grant physical
printer control. Production dispatch/ownership checks and existing inventory
authority remain unchanged. Use consent-driven read-only diagnostics if a
future physical-validation interface is added. A lab session must not
automatically connect to an existing production printer, change firmware,
start a print or bypass physical inspection.

## Research phases (non-blocking, no release dates)

1. **Virtual printer foundation:** evaluate Mainsail's Virtual Klipper
   Printer (actual Klipper/Moonraker services with simulated hardware);
   isolate virtual endpoints and test existing WREX-C adapters. Compare
   with OctoPrint's Virtual Printer and other established simulators.
2. **Protocol simulation:** add a FlashForge stock LAN behavioral simulator
   using authorized documented observations, sanitized fixtures, exact
   request/response contracts, deterministic faults and separate simulator
   identities. A mock only reproduces behavior we model; it cannot prove
   future unknown firmware compatibility.
3. **Onboarding and compatibility matrix:** test provider families,
   printer/profile/tool mapping, telemetry, file-transfer acknowledgment,
   command state, cancellation/recovery, ownership and local/hosted
   accounting in isolated test environments. Track manufacturer/model,
   hardware/mainboard/controller revision when reliably known, exact
   firmware/build, adapter revision, and capability-specific evidence.
   Unknown hardware/firmware combinations remain unverified. Reuse the
   existing firmware-scoped reference registry, not a competing production
   grant or inventory ledger.
4. **Version comparison and fleet tests:** compare available versions under
   repeatable conditions, test many virtual printers and injected failures,
   and produce machine-readable reports with test scope, evidence, missing
   capability and limitations. Research whether officially accessible
   manufacturer firmware services can run in isolation on their actual
   architecture or through QEMU with appropriate hardware models. No
   protections bypassed, no assumption that binaries can be redistributed,
   and no automatic physical firmware updates/downgrades.
5. **Targeted physical validation:** verify specific model/revision/firmware
   and capability on authorized devices with operator supervision. Community
   testing supplements the lab, checks actual hardware and catches behaviors
   not modeled. Use non-production configurations and protect credentials.
   Do not claim that simulation verifies motion, electrical/thermal
   behavior, hardware sensors, collision avoidance or real print quality.
6. **Potential standalone operator/farm release:** only after independent
   reliability/usefulness, packaging, security and pre-public-release
   licensing review. Provide an independent virtual environment, test
   scenarios, compatibility reports, documented integration interfaces,
   and clear opt-in separation from physical production. Preserve the
   project's local-first and optional-account philosophy; commercial or
   enterprise decisions remain deferred, not part of this entry.

## Evidence tiers (capability-specific, not blanket support)

- Experimental: adapter/profile under development.
- Virtually validated: named simulator or executable service version passed
  explicit tests; record whether it is mock or real firmware service.
- Hardware tested: identified physical revision/firmware passed targeted
  supervised checks.
- Verified: required physical and regression checks passed for the specific
  capability and configuration. No automatic promotion from mock results.

A firmware change should invalidate only relevant verification and
operational eligibility. Retain manual bookkeeping, offline slicing,
local export and unrelated features. The lab supplies evidence; existing
WREX products retain authorization, transfer/start separation, reconciliation
and review policies.

## Related preparation (not production implementation)

- WREX-S `wrex/stability-hardening`: connection-failure scenarios,
  held local database restore and firmware-scope reference tests.
- WREX-C existing stock LAN adapters and read-only E4 bridge fixtures.
- WREX-S slice regression workflow (reference multicolor coin).
- Compiler-cache pilot remains independently planned for the first native
  build after E3 acceptance.

Existing references to evaluate:
- https://github.com/mainsail-crew/virtual-klipper-printer
- https://docs.octoprint.org/en/main/development/virtual_printer.html
- https://github.com/CrealityOfficial/K1_Series_Klipper
- https://www.qemu.org/docs/master/system/targets.html

**Release gate decision:** the initial stable WREX release does not depend
on implementing, validating or releasing the Printer Compatibility Lab.

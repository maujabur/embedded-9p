# AGENTS.md

## Mission and coordination

Build a reusable, bounded embedded 9P server, initially targeting ESP32 and native Linux v9fs interoperability. Read README.md, relevant issues and architecture/interface/semantics/transport documentation before changing code.

- 00i (Mauricio): project owner, physical bench and approval of persistent environment changes.
- 005: technical coordination and review.
- All dispatched agents may commit and push contributions within their assigned scope, including independent audit reports. Only one implementation agent at a time may modify a shared implementation scope; parallel implementation requires explicitly assigned disjoint scopes and separate branches/worktrees. Do not independently start another mission. The coordinator explicitly signals handoff.
- Read [coordination/README.md](coordination/README.md), [STATUS.md](coordination/STATUS.md) and [DECISIONS.md](coordination/DECISIONS.md) at dispatch. Read-only audits must not change the audited code; publication of their own report is permitted when authorized by the mission.
- At the start, inspect git status, branch, HEAD and remote changes. Preserve user changes. Never force-push or overwrite another contributor's work.
- At handoff, publish scoped commits and a report under coordination/reports/ (or coordination/audits/ for audits), report exact SHA, CI status, outstanding issues, interface changes and next recommended action. Stop and wait for the next dispatch.

## Engineering

- Keep protocol, transport and resource provider separate. The portable C core must not depend on ESP-IDF, POSIX, MQTT or PSRAM.
- Target plain 9P2000 first; use the specification and independent client behavior to resolve ambiguity. Record deviations and rationale.
- Bound memory, frames, FIDs, connections and pending operations. Validate untrusted input, buffer ownership, offsets, lifetimes and cancellation.
- Preserve hardware interlocks and distinguish accepted commands from confirmed physical execution.
- Do not expose unauthenticated plaintext 9P to untrusted networks.
- Keep changes scoped, maintain tests and CI, and document public interface changes. Avoid speculative features.
- Test malformed inputs, failure paths and recovery. Use sanitizers, independent vectors/clients and mutation checks where useful. Round-trip tests alone do not establish protocol conformance.
- Distinguish measured results, calculations, estimates and unverified assumptions. A successful build is not hardware validation; a socket test is not a Linux mount test.

## Development tools and environment

Treat the development environment as reusable infrastructure, not disposable scratch space.

- Inspect existing tools and versions before installing anything.
- If a missing tool is broadly useful across projects (compiler, cross-toolchain, debugger, sanitizer, static analyzer, protocol inspector, build or test utility), proactively recommend a persistent installation to 00i.
- Explain its purpose, reusable benefits, proposed version/source, installation location, privileges, and relevant cost or system impact. Request approval before persistent installation, privileged commands, or changes to system configuration. Provide a reproducible command or procedure when appropriate.
- Do not silently install reusable tools under /tmp and assume they will remain available. Temporary experiments are acceptable; report their location and ephemeral nature, and propose promotion if valuable.
- Keep project-specific dependencies isolated and reproducible using documented manifests, scripts or pinned versions. Do not globally install them merely for convenience.
- Record required tools, versions and setup commands in appropriate project documentation. Do not commit tool binaries, credentials, machine-specific paths or unrelated environment changes.
- If a missing tool blocks a test, state the blocker explicitly and ask 00i for assistance rather than claiming the test passed.

## Physical validation

The initial bench is an ESP32-S3-Zero with 4 MB XMC flash and 2 MB AP Memory PSRAM. Treat these as owner-reported specifications until independently verified. Do not require PSRAM for the basic server. Confirm board pin mapping and obtain authorization before flashing or changing attached hardware.

## Reporting

Report scope, evidence, commits, tests actually run, CI status, limitations, decisions requiring approval, and the next handoff. Do not claim completion beyond the evidence. Escalate conflicting requirements or meaningful architecture changes to 005/00i before proceeding.

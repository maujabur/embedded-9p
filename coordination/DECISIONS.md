# Decision log

## D001 — Shared repository collaboration (2026-12-14)

Approved by 00i: all agents may commit and push their scoped contributions. GitHub is shared project memory. Separate coordination records from product documentation. Preserve implementation scope exclusivity, no force-push, and existing environment/hardware authorization rules. Use unique report paths and pinned audit SHAs.

## D002 — Audit disposition (2026-12-14)

005 proposes a directed correction round before embedded integration; detailed missions are not yet dispatched. B01 and B03 require correction; B02 is an embedded acceptance criterion rather than a prerequisite to writing the adapter. C10 is prioritized. Preserve synchronous architecture; defer pending operations to issue #4. Detailed technical decisions remain subject to mission review.

## D003 — Conditional M001 acceptance and M002 dispatch (2026-12-14)

005 accepts M001 conditionally based on independent audit a83f3b6495e6ddb98bd0ea4136066537034a40e0. Approve typed storage, explicit CMD flag, unified truncate and strict UTF-8. Provider truncate errors must preserve content and length; core cannot restore provider bytes. Open+truncate remains non-atomic across sessions. Absent open callback is implicit logical acquisition; clunk must support that case. Require attempt-count and callback lifecycle regression tests before interface freeze. Assign localized follow-up to sole active implementation agent Primo 002 in M002. Linux mount tests require separate authorization; B02 remains embedded acceptance criterion.

## D004 — Return M002; keep Linux validation blocked (2026-12-14)

005 reviewed independent audit 589a29c0f1a68ef833f4ce154ef9f58811540219. M002 is NOT accepted: R1 resource ownership and cleanup, R2 errno-oracle false positives, R3 stale clock at connection promotion and R4 late send must be corrected with deterministic regressions. Dispatch sole implementing agent Primo 002 through M002-C. CI success does not override adversarial evidence. No mount/modprobe/umount or root probe execution is released; 00i's prior approval is conditional on later explicit technical acceptance and release. Maintain ESP-IDF hold until transport review and Linux validation. Scope any security-adjacent testing to this authorized project's local reliability and safety requirements.

## D005 — M002-C-R disposition, narrow closure mission (2026-12-14)

005 accepts the independent review at b926d12af424bb803df2632790adfe8765c9e99c: R3 resolved, but M002 still not accepted. Require R4 simultaneous setup/send deadlines, R1 owned mount lifecycle including recovery F and cleanup failure, and R2 correct classification of observed errno/probe failures before any Linux privileged run. Dispatch M002-D narrowly to Primo 002. Deferred nonblocking issues remain deferred with rationale; no architecture reset. Previously conditional 00i authority is NOT an execution release; exact scope confirmation and explicit 005 release are required after independent closure review. ESP-IDF remains on hold.

## D006 — Parallel scoped implementation (2026-12-14)
M002-D-R closes R3/R4, leaves R1/R2 test harness blockers. Allow build-only ESP-IDF integration in parallel with harness corrections, on separate branches/worktrees. No shared code edits or main publication by implementers; 005 reviews and coordinates integration. Linux privileged validation remains blocked; hardware release separately gated. SDK 5.5.6 reference, 6.0.2 compatibility. No ModemManager changes absent evidence.

## D007 — M002-F technical release for Linux validation (2026-12-15 UTC)
005 accepts the independent [M002-F audit](https://github.com/maujabur/embedded-9p/blob/e5103bad81409b1fcd5759d8302f4417e2fd1ff9/coordination/audits/20261215-0025_codex_m002f-review.md). R1/R2 closed for release; R3/R4 remain closed. Residual R1 helper registration failure may delay cleanup approximately 41 s in an induced test; fix later, not part of privileged procedure. R2 simulation requires fresh private temporary directory and table. Technical release applies only to clean implementation SHA 65fa7619a1a0762ae2026511ecf674bb5c1cee83 and its docs/linux-mount-m002.md sections 0–5, runs A–F sequentially, loopback port 5640, /mnt/e9p and /mnt/e9p2. Proposed host: server, subject to explicit 00i authorization of host, SHA and exact ten privileged operation categories. Codex executes only after that authorization, stops on failure or uncertainty, preserves evidence and reports cleanup and module state. No integration, hardware, network changes, installation, netns, tc or sysctl. Functional acceptance remains pending. M003 physical release is separate.

### D007 authorization
00i expressly authorized server, SHA 65fa7619a1a0762ae2026511ecf674bb5c1cee83, runs A–F and all ten documented privileged operation categories within D007. Preserve evidence and verify cleanup. No additional hardware, installation or network authorization.

## D008 — Experimental embedded identification release
005 accepts M003-B independent audit 193c5a2432aef0cc7a4e4ccbd0e5b815e6006e57 for experimental progression, not definitive acceptance. Duplicate manifest offsets require explicit mapping verification before any flash release. 00i expressly authorizes serial opening, ROM identification without stub and necessary resets on server for serial 68:EE:8F:DA:A8:58. No writing or erasure. Flash authorization remains separate.

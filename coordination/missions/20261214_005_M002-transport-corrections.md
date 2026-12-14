# M002 — Transport corrections and validation

Dispatched by 005 to Primo 002 (Kiro CLI). Issue #2 follow-up. Baseline a83f3b6495e6ddb98bd0ea4136066537034a40e0. Read AGENTS.md, coordination protocol, STATUS, DECISIONS, original audit and M001-R audit.

## Scope
- B03: configurable absolute admission/initial negotiation and attach deadline, not indefinitely extended by partial input or repeated Tversion; established idle sessions remain allowed. Define lifecycle, renegotiation behavior, defaults and observability. Test silent peer, version-only peer, repeated negotiation, legitimate attach, established idle and slot recovery.
- C01: initialize descriptor sentinels immediately and ensure safe cleanup for every partial allocation failure; deterministic fault injection, verify unrelated fd 0 remains intact and counts correct.
- C02: enforce frame deadlines before dispatch, including late completion; monotonic time and documented scheduling tolerance. Test no late command side effects.
- C03: bounded accept work per poll round; verify progress of established sessions under connection pressure.
- C04: classify mandatory versus optional socket options, check failures, report effective settings and degraded behavior; no unsupported claims about lwIP.
- C10: negative tests must assert intended errno, reject timeout/disconnect/local failures, verify session survival and unchanged state. Improve tests without requiring privileged execution during this mission.
- M04: record requested/server/negotiated msize separately, SHA, configuration, versions and actual mount options in experiment reports/scripts.
- C06 already corrected in M001; verify no regression.
- Resolve M001-R C07 follow-up in a separate scoped commit: provider truncate failure must leave content and length unchanged (provider obligation, not core rollback); document that open+truncate is not atomic across concurrent sessions. Missing open callback means implicit successful logical acquisition; clunk must tolerate it and be called exactly once on rollback/release. Count truncate attempts before veto, assert exactly one on failure and zero after open veto; add optional callback combination coverage. Address remaining low-severity M001-R test specificity and alignment misuse findings where straightforward; report anything deferred. No broad API redesign.

## Acceptance and boundaries
Run independent wire tests, deterministic fault injection, GCC/Clang sanitizers and available strict/32-bit builds; test admission, timeout and fairness without privileged network changes. Document actual commands/results and limitations. Keep bounded synchronous design, REJECT_NEW, established idle semantics and existing transport recovery principles. No ESP-IDF, pending events, MQTT, installations, sudo, mount, netns, serial, flashing or persistent system changes. Prepare precise Linux mount validation procedure (including M001-R cases) for separate 00i authorization; do not execute privileged tests. Check CI and report exact observed SHA. Publish scoped commits and timestamped report, fast-forward only; stop on conflicts or unexpected remote changes. No STATUS/DECISIONS edits or self-acceptance. Stop after report publication.

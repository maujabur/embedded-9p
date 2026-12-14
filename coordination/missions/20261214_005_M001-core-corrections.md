# M001 — Portable core corrections

Status: dispatched. Coordinator: 005. Assignee: Primo 001 (Kiro CLI). Issue: #1, follow-up. Baseline: 62aaed4a4e16346e159cbd72a2f96fd112ffe8d5. Audit baseline: e2866fcbd0a876466fcd0915b383d467001b0ff8.

Read AGENTS.md, coordination/README.md, STATUS.md, DECISIONS.md and [independent audit](../audits/20261214-1224_codex_pre-esp32.md). Verify findings against code before changing it.

## Scope and decisions

- B01: replace incompatible typed storage casts with actual typed session and FID objects; preserve caller ownership, bounded memory, no allocation inside core, C99 and C++ header usability. Migrate all callers, including minimal POSIX allocation/init adaptation and tests, without changing TCP policy. Document API break and alignment/capacity contracts.
- C05: commit directory cursor only after successful read; test failed restart and continuation.
- C07: define one truncation policy for finite content and explicit no-op command resources. Ensure Topen OTRUNC and Twstat length=0 agree, validate permissions and avoid side effects on failed open; document callback ordering and atomicity limitations. No silent successful truncation of finite content. Update synthetic provider and independent wire tests as needed.
- C08: validate UTF-8 for protocol text and provider names/owner where applicable; reject malformed sequences, overlong encodings, surrogates and out-of-range codepoints; preserve valid UTF-8 and existing NUL policy. Do not apply text validation to binary payloads. Document behavior and test boundaries.
- C09: handle INT_MIN and unknown error values without signed overflow.
- C06 may be fixed in the synthetic provider if needed for consistent finite-content semantics; otherwise explicitly defer to transport mission.

## Acceptance

Regression tests for each confirmed defect, independent wire vectors where relevant, GCC/Clang strict builds, sanitizers, optimized/LTO tests and available 32-bit/Cortex-M/Xtensa compile checks. Record actual commands, results and skipped checks. Compare memory footprint against baseline; preserve synchronous bounded design. Run existing nonprivileged tests. Do not install tools, use sudo, mount, access serial, flash, change network/system settings or request blanket permissions. If a finding requires a materially different architecture or privileged test, report the blocker and continue independent work.

No TCP policy changes, ESP-IDF adapter, events, MQTT, or hardware work. No other implementation agent concurrently. Keep commits scoped; inspect staged diff and remote state; push main only by fast-forward. Stop on unexpected changes/conflicts; never force push. Publish a report under coordination/reports/ with UTC timestamp, M001, baseline, implementation SHAs, tests, limitations, interface changes and remaining issues. Report CI status as observed, not assumed. Do not edit STATUS/DECISIONS or self-approve. Stop after publication and await review.

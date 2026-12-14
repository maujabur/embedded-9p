# M001 report — portable core corrections

- Author: Primo 001 (Kiro CLI). Mission: [M001](../missions/20261214_005_M001-core-corrections.md), issue #1 follow-up.
- Report time: 2026-12-14 12:53 UTC.
- Baseline: 62aaed4a4e16346e159cbd72a2f96fd112ffe8d5 (HEAD at start: d4bfcb27df405083e1f44fd2a7118df9ea12da8d, mission dispatch commit). Audit baseline: e2866fc.
- Implementation SHA: d92646fb789e968cf812e20f6bab915f9c4c9432 (single commit, pushed to main by fast-forward; no remote changes at start).
- CI: not observed. The push triggers `.github/workflows/ci.yml`; I did not poll GitHub from this session. Reviewer should read the run for the implementation SHA.

## Findings verified against code, and what changed

| ID | Verified | Change |
|---|---|---|
| B01 | Yes. `e9p_session_init` cast a `uint64_t[]` to `e9p_session` and `e9p_fid[]`. | New signature `e9p_session_init(e9p_session *s, e9p_fid *fids, size_t fid_cap, cfg, prov, ctx)`. Caller declares real typed objects. `E9P_SESSION_MEM`, `E9P_SESSION_STORAGE`, `E9P_MEM_ALIGN` removed. Alignment is checked with a C99 `offsetof` probe (`E9P_ERR_ALIGN`). `fid_cap < max_fids` gives `E9P_ERR_NOSPACE`. Failed init leaves objects unmodified. POSIX transport now `calloc`s the typed objects (no TCP policy change). |
| C05 | Yes. Offset-0 restart reset the cursor before the pack could fail. | Cursor computed locally and committed only if the reply is an Rread. |
| C07 | Yes. Topen\|OTRUNC depended on `open`, Twstat on `truncate`. | One policy in the core (`do_truncate`). Finite content (default): `truncate(0)` hook, or `Operation not permitted` if NULL. New node flag `E9P_NF_CMD`: truncation to 0 is an explicit no-op, other lengths `wstat prohibited`. Topen order: checks, `open` (mode with OTRUNC cleared), `truncate(0)`; on truncate failure the core calls `clunk` and the fid stays unopened. Impossible truncation (finite, no hook) is refused before any callback. |
| C08 | Yes. Only NUL was checked. | `e9p_utf8_valid` (strict RFC 3629) applied in the codec to every string on decode and pack, and in `e9p_session_init` to node names and `owner`. Binary payloads untouched. NUL policy unchanged. |
| C09 | Yes. UBSan reports the negation. | `INT_MIN` maps to the generic text. |
| C06 | Yes. | Fixed in `examples/synth.c`: empty write is a no-op. |

## Decisions I made that 005 should review

1. **New `e9p_node.flags` field and `E9P_NF_CMD`.** The mission required "explicit no-op command resources" without saying how to mark them. A node flag is the smallest explicit mechanism. Cost: `e9p_node` grows 16 to 20 bytes on 32-bit (24 stays 24 on x86-64). Existing positional initialisers with 4 fields trigger `-Wmissing-field-initializers` under `-Wextra`; I updated tests and synth. Alternatives: a provider callback `is_cmd`, or a private mode bit.
2. **Refusal error code.** Finite content without a hook returns `Operation not permitted` (EPERM) on both paths. Previously Twstat with length != 0 and no hook gave `wstat prohibited`, and length 0 succeeded silently. The latter is the behaviour the mission asked to remove.
3. **`open` no longer sees OTRUNC.** Truncation is the core's job; this avoids double truncation. Providers that acted on OTRUNC in `open` must move that to `truncate`.
4. **Invalid UTF-8 in a request gives `protocol botch`** (the existing `E9P_ERR_STRING` path), not `illegal name`. A Linux client sending a non-UTF-8 filename now gets EPROTO instead of ENOENT. This is not exercised by any Linux test I could run.
5. Test-only: initialised `n` in `tests/test_codec.c` because gcc `-O3 -flto` raised a `-Wmaybe-uninitialized` false positive. It is present at baseline (confirmed on a baseline worktree).

## Interface changes (all in docs/interfaces.md change log)

API break in `e9p_session_init`; removed three macros; `e9p_node.flags` appended; `E9P_NF_CMD`; `e9p_utf8_valid` added to `e9p_codec.h`; `open` callback mode excludes OTRUNC; `truncate` callback also serves Topen. Documentation updated: interfaces, semantics, memory, architecture, esp-idf-handoff.

## Tests actually run (host: Debian, gcc 14.2.0, clang 19.1.7, arm-none-eabi-gcc 14.2.1)

Check counts (default `make SAN=1 test`): codec 148187 → 136685, core 1201040 → 1201349, tcp 488 → 495. All 0 failures.
The codec count fell although I added codec checks: the mutation fuzzer's accepted frames dropped from 145484 to 133979 (random fuzz 2035 → 2034) and the fuzzer checks each accepted frame. Mutated strings now fail UTF-8 validation, which is the intended effect of C08 (measured by comparing the fuzz summary lines; the per-frame attribution was not separately instrumented).

| Check | Result |
|---|---|
| `make CC=gcc SAN=1 test`, `make CC=clang SAN=1 test` (ASan+UBSan, strict `-Werror` flags) | pass |
| `-O0 -g`, `-O3 -fstrict-aliasing`, `-O3 -flto`, `-O2 -g -flto -fno-strict-aliasing`, gcc and clang | pass |
| `-Os`, gcc and clang | pass |
| `-m32` (`make CC=gcc CFLAGS="-O2 -g -m32" test`), all three test programs executed | pass |
| arm-none-eabi-gcc `-mcpu=cortex-m0plus/m4/m7 -mthumb -Os -ffreestanding`, strict flags, codec+core | compile, no warnings (compile only, not run) |
| C++ header use: `g++ -std=c++11 -Wall -Wextra -pedantic`, `clang++ -std=c++17`, `-fsyntax-only`, typed static `e9p_session`+`e9p_fid[]` init | pass |
| `make server` | builds |

**Skipped:** Xtensa (`xtensa-esp32s3-elf-gcc` not found on PATH in this session; docs/memory.md says the bench has it, but I did not search or install). `tests/mount_*.sh`, `tests/netns_silent_loss.sh` (need privilege). No Linux mount test was run, so C07/C08 behaviour with v9fs is unverified. No hardware.

### New regression tests

- B01: init arguments, misaligned `s` and `fids` (`E9P_ERR_ALIGN`), `fid_cap` short/exact/larger, only `max_fids` entries cleared, failed init leaves session intact, tables pre-filled with 0xA5.
- C05: failed restart at 0 then continuation; failed read at the continuation offset; bad offset leaves cursor.
- C07: call order (open before truncate via sequence counters), `open` mode without OTRUNC, truncate veto undoes open (clunk) and leaves fid unopened, failed open does no truncate, permission/dir checks before callbacks, no-hook refusal on both paths, CMD no-op on both paths with and without hook, CMD length != 0 refused.
- C08: 24 hand-built Twalk frames (independent of the packer): valid 1–4 byte forms, U+10FFFF, U+D7FF, U+E000; stray continuation, C0/C1 overlongs, E0/F0 overlongs, surrogates, > U+10FFFF, F5, FF, truncated and bad-continuation sequences; NUL still rejected; Twrite binary payload with invalid UTF-8 and NUL not rejected. Validator boundary tests; pack-side rejection in test_codec; provider names/owner at init; valid UTF-8 provider names reach Rstat.
- C09: `INT_MIN`, `INT_MIN+1`, `INT_MAX`, 0, `±E9P__COUNT`.
- C06: TCP test, empty write at offset 100 leaves scratch length 3.

### Mutation checks (manual, SAN=1, then reverted)

Each mutant made at least one new test fail: C09 (restore `-code`: UBSan trips), C08 codec (disable validation: 17 failures), C08 tree (disable name check: 2), C05 (early cursor reset: failures, plus an ASan SEGV in the test after a failed parse), C07 (skip truncate in open: 9; NULL hook returns 0: 2; remove clunk undo: 4), C06 (remove empty-write guard: 1).

## Footprint (compared with baseline 62aaed4)

| Item | Baseline | M001 | Method |
|---|---|---|---|
| `e9p_session` / `e9p_fid` | 28 / 16 (32-bit), 40 / 16 (x86-64) | same | `sizeof` probe, -m32 and native |
| `e9p_node` | 16 (32-bit), 24 (x86-64) | 20, 24 | same |
| Session RAM per connection | 28 + 16 x n | same | |
| Cortex-M4 `-Os` text: codec / core | 3029 / 3562 | 3217 / 3782 (+188 / +220) | `size` |
| x86-64 `-Os` text: codec / core | 4889 / 5536 | 5200 / 5723 (+311 / +187) | `size` |

Design remains synchronous and bounded; no allocation in the core; `max_pending` still 0.

## Limitations and remaining issues

- Xtensa check and Linux mount tests not done (above). 005 or 00i should run the mount smoke tests against this SHA to confirm `echo 1 > led`, `>`, `truncate` and `ls` still work; I expect they do because Linux uses the Twstat path, which the TCP tests cover.
- Open+truncate is not atomic (documented).
- `E9P_ERR_ALIGN` check on typed pointers is a misuse detector only; a misaligned pointer is already UB at the call site.
- C06 only fixed in the synthetic provider; core still delivers empty writes (by design).
- Unchanged and out of scope: B02, TCP policy, issue #4.

## Next recommended action

005 reviews this report and d92646f, checks CI, and decides on items 1–4 under "Decisions". Mount smoke test by 00i/005. Then dispatch the transport mission. I have stopped and await review.

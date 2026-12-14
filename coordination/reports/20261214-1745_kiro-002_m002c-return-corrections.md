# M002-C report — corrections after the M002-R audit

- Author: Primo 002 (Kiro CLI). Mission: [M002-C](../missions/20261214-1732_005_M002-return-corrections.md). Audit: [M002-R](../audits/20261214-1645_codex_m002-review.md). Decision D004.
- Report time: 2026-12-14 17:45 UTC (host clock).
- Baseline: 589a29c (HEAD at start 2edaf73, equal to origin/main; no remote changes during the work). Fast-forward pushes only.
- **Last implementation SHA: 1380cfeb1b1bc3adc97ad5066a1df4dafb31dfdc.**
- CI at that SHA: run 49348177317, success (gcc+sanitizers, clang+sanitizers, 32-bit, Cortex-M). Two earlier pushes failed in CI and were fixed (below). CI at the SHA of this report commit was not observed.
- **Privileged Linux tests: NOT executed.** No mount, modprobe, umount, sudo, netns, tc, install, serial or firmware. The privileged scripts were changed and are covered only by unprivileged stubs.

## Commits

| SHA | Content |
|---|---|
| 89d6423, dad4b7c | R3, R4, quality items in the transport (dad4b7c fixes a log line whose test failed in 89d6423) |
| aa6cdd5 | R2 strict oracle, `errno_probe` v1 output, ownership and msize libraries |
| 790d672 | R1/R2/M04 wiring in `mount_smoke.sh`, `mount_admission.sh`, `netns_silent_loss.sh`, `test_script_guards.sh`, docs |
| 7d463a4 | CI fix: the oracle waited for a grandchild holding the probe's pipe |
| 1380cfe | CI fix: glibc `strstr` macro rejected by the CI clang under `-std=c99 -pedantic` |

## Findings: what was done and how it is tested

| ID | Fix | Regression evidence (failing before / passing after) |
|---|---|---|
| R3 | `conn_start` reads the clock at the actual promotion; `admit_waiting` re-reads it per waiter; sweeps read it per connection. Priority documented (free slot, then hook, then expired grace). Queue time and setup window are separate budgets. | Controlled clock (`test_tcp_faults`): a provider `clunk` advances the clock 1000 ms while the slot is freed, window 500 ms, waiter with a queued Tversion. Both by peer close and by hook eviction. Window then runs exactly 499/500 ms from promotion. Priority pinned both ways. Mutation (stale clock in `conn_start`) fails 4 checks. |
| R4 | Fresh `DL_SEND` check before a POLLOUT write; progress dated at the send; a queued reply dated after the provider callback. | `poll` hook advances 99/100/1000 ms: delivered/closed/closed. Slow provider read (1000 ms) with a 500 ms send budget survives. Two mutations fail (2 checks each). |
| C02 | Regression for the final pre-dispatch check. | `recv` hook advances the clock after the recv that completes the frame; late: `writes == 0`, closed; on time: dispatched. Removing only that check fails 2 checks. |
| Tversion telemetry | `phase_after` acts only when the frame unpacks as a Tversion (what the core handles), not on the raw type byte. | Malformed 7-byte Tversion with and without a remaining fid: Rerror, `renegotiations == 0`, still established 5 s past the window. A refused-but-handled Tversion (msize 100) resets and counts. Mutation to raw byte fails 4 checks. |
| C03 | Persistent `accept()` errors count (`accept_errors`) and pause only the listener 100 ms; dead waiters probed and dropped each iteration. | EMFILE injection: at most 8 attempts over about 400 ms of fake time while an established session is served and recovery admits the queued peer. Dead-waiter test under a readable listener. Mutations (no pause, no waiter sweep) fail. |
| C04 | Report has `refused`, `degraded`, `readback_failed`; read-back gaps counted separately from service; `TCP_USER_TIMEOUT` read as unsigned and limited to `INT_MAX`; `SO_REUSEADDR` failure counted. | Limits and refused/degraded report tests. |
| C01 | `fd 0` guard works when stdin starts closed; open-fd count covers up to `sysconf(_SC_OPEN_MAX)`. | `test_tcp_faults 0<&-` passes (gcc, clang, 32-bit). |
| R2 | `errno_probe` prints exactly one `RESULT v1 ...` line (`ok`, `err`, `short`; no invented errno). Oracle: status, exit code, stage and errno must agree; abnormal status, timeout (with `-k`), disconnect-class errno, usage error, short write, wrong stage fail. Rerror evidence is typed (`T:text`, `*:text`), restricted to the probe's own window and judged after the reads; an unreadable log fails. State = size, mode and SHA-256 with every read required to succeed; refused creations must be absent; the connection must be unchanged from first to last check. | `test_errno_oracle.sh`: 61 checks including the six counterexamples (success, ECONNRESET, failing state reads, rc 139, short write, missing log), multi-line output, stubborn and detached grandchild, late log lines. 14 oracle mutations plus the pipe regression each fail a test. |
| R2 admission | `mount_admission.sh`: mount exit status 32, exactly one `refuse ... (grace period expired)` in the window, no other refusal, no second mount, grace timing, no admit/close for the first session, first mount reads. | Only the abort paths run unprivileged (stub). Pass criteria themselves unexecuted. |
| R1 | `lib_mount_owner.sh`: preconditions before any trap; mount registered by mountinfo identity after our own mount succeeded; umount and forced/lazy umount only on an unchanged identity; server and clients tracked by pid and start time (no `pgrep`); stopped server resumed before umount; bounded TERM/KILL reaping with `RESIDUE`; `rmdir` only for directories we created; root probe calls are read-only and gated on probe digest, owner, mode and mount ownership. Netns script: trap only after the first namespace exists, mounts by the same rules (still excluded, unexecuted). | `test_script_guards.sh` (61 checks, stub `sudo`, fake mountinfo): busy mount point or mount below it, failed mount, replaced mount, vanished mount, ambiguous result, escaped paths, failing umount with forced fallback only on our identity, never-acquired mounts, stubborn/stopped/stale-reference children; `mount_smoke.sh` and `mount_admission.sh` abort with exit 1 and zero sudo calls for a busy mount point (and second point, and port in use by a foreign server, which stays running). Mutations of the library (identity, busy check, force guard, CONT, child check, msize wire check) each fail a test. |
| M04 | Each run has a private output directory and a fresh build with recorded digests; the dirty-tree refusal (`ALLOW_DIRTY=1` recorded). `lib_msize.sh` collects client request, server maximum, logged Tversion/Rversion pair and the live mount value; unknown, non-numeric, inconsistent or `EXPECT_NEGOTIATED`-mismatching values fail. The server now logs `Tversion msize=X -> Rversion msize=Y`. `docs/results/README.md` marks the historical mislabel as historical; nothing edited or invented. | msize cases in `test_script_guards.sh`; log line test in `test_tcp_faults`. |

## Tests actually run (this host, Linux 6.12.113, GCC 14.2.0, Clang 19.1.7)

- `make SAN=1 test` with gcc and with clang, and `make CC=gcc CFLAGS="-O2 -g -m32" test`, on the final sources: codec 136685, core 1201619, `test_tcp` 599, `test_tcp_faults` 342, oracle 61, script guards 61 checks, 0 failures. The faults test also passes with stdin closed.
- `shellcheck -S warning -x tests/*.sh` clean; `bash -n` on every script; Cortex-M0+/M4 freestanding compile of codec and core.
- The CI clang failure (`strstr` macro under `-pedantic`) did not reproduce locally with clang 19; the fix (`(strstr)`) was confirmed by CI only.

## Deferred, with reasons

1. **Misaligned-pointer probe in `test_core.c`** (M001-R, low): still on by default with an opt-out macro; the reviewer prefers explicit opt-in. Not changed to avoid losing the only `E9P_ERR_ALIGN` test in CI; to be decided by 005. Remaining non-fatal union reads after `CHECK` and the per-byte binary Twrite identity are also unchanged.
2. **Per-socket injection of `socket`/`listen`/`getsockname` failures** (C01): not added; allocation, bind and bad address are covered.
3. **Time quotas for EINTR retries in `recv`/`send`, callbacks and logging** (audit C03): not added.
4. **Kernel arrival time of the first byte** (C02 tolerance): documented limitation, unchanged.
5. **Netns script** was only made ownership-safe; it needs `ip netns` and `tc`, is not in the procedure, and was not run.
6. Stub-based tests cannot prove the real kernel's `mount` exit status (32 expected), `ss -p` output format, or the exact errno mapping. They are checked by the first real run.

## Interface and behavior changes

`e9p_tcp_stats` gained `accept_errors`, `sockopt_readback_failed`; `e9p_tcp_sockopt_report` gained `readback_failed`, `refused`; `src/posix/e9p_tcp_hooks.h` gained clock/poll/accept4/recv/send seams (test builds only). Behavior: setup window starts at promotion; late send progress no longer rescues an expired send deadline; accept errors rest the listener 100 ms. Documented in `docs/transport.md`, `docs/linux-mount-m002.md` (complete list of privileged operations including `/mnt/e9p2`, separate modprobe calls, mkdir/rmdir and the root probe), `docs/interfaces.md` unchanged beyond M002.

## Next action

Independent review by 005/Codex. Real mount procedures are **NOT EXECUTED** and remain blocked until 005 releases them and 00i confirms the exact scope in `docs/linux-mount-m002.md`. Stopping.

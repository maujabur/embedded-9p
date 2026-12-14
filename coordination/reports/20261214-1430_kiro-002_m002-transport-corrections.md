# M002 report — transport corrections and validation

- Author: Primo 002 (Kiro CLI). Mission: [M002](../missions/20261214_005_M002-transport-corrections.md). Issue #2 follow-up.
- Report time: 2026-12-14 14:30 UTC.
- Baseline: e053b1d (HEAD at start, equal to origin/main; mission names a83f3b6 as audit baseline). No remote changes during the work; pushed by fast-forward.
- Implementation commits (three, in order):
  1. `16855fc` M001-R follow-up (C07 contract, attempt counts, test specificity). Separate scoped commit as required.
  2. `9ac602c` transport B03, C01, C02, C03, C04.
  3. `8c1ba26` C10, M04, Linux procedure. **Last implementation SHA: 8c1ba2645e208d29f2fe357175b0e8e1936458e0.**
- CI: run 49307807317 on 8c1ba26, success (gcc+sanitizers, clang+sanitizers, 32-bit, Cortex-M). The commit carrying this report is a later SHA; its CI was not observed by me.

## Results per item

| Item | Change | Evidence |
|---|---|---|
| B03 | `setup_timeout_ms` (default 10000, 0 off). Absolute from admission to first accepted Tattach; input and repeated Tversion never move it. Tversion on an established connection returns it to NEW with one fresh window. Established idle is exempt (latch survives clunk of all fids). Phase and time left exposed to the admission hook; `stats.setup_timeouts`, `renegotiations`. | test_tcp: silent peer, version-only, repeated Tversion every 100 ms, trickled valid frames (frame timer satisfied, window still closes it), attach then 1.7 s idle, renegotiation twice, late Tattach discarded, slot recovery (waiter promoted, `rejected == 0`), window off, phases seen by hook. |
| C01 | Sentinels `fd = -1` set immediately after the table allocation. | test_tcp_faults: Nth-allocation failure for every N (3-conn and 1-conn profiles): NULL/ENOMEM, zero leaks, zero `close()` calls, fd 0 (a pipe the test installed) intact, open-fd count unchanged. Also bind failure and bad address. Reverting the fix makes this test fail (fd 0 closed). |
| C02 | Deadlines swept before polling, re-checked at the top of each frame and again, with a fresh clock, immediately before `e9p_session_handle`. | Late tail of a Twrite after an unpumped sleep: closed, provider `writes == 0`, led unchanged; on-time control dispatches. Mutation removing the checks fails 5 checks. |
| C03 | `E9P_TCP_ACCEPTS_PER_TURN` = 4 per `run_once`; `stats.accept_budget_hits`. | Flood test, 40 rounds x 8 dials: max accepts per iteration 4 (mutant without budget: 8); an established session got its reply from one iteration in all 40 rounds. |
| C04 | Options classified. REQUIRED when configured: SO_KEEPALIVE, TCP_KEEP*, TCP_USER_TIMEOUT. OPTIONAL: TCP_NODELAY, SO_SNDBUF, SO_RCVBUF. Every failure counted and logged with errno; required failure refuses the connection unless `allow_degraded_sockopts`. Effective values read back (`e9p_tcp_sockopts_last`, log line). | Each required option failing alone refuses; each optional serves; degraded mode shows the real (non-configured) keepidle; all-fail with nothing configured still serves. Keepalive values above INT_MAX rejected. No claim about lwIP (docs say unverified). |
| C10 | `tests/lib_errno_oracle.sh` + `tests/errno_probe.c`. A refusal passes only with the intended errno, server Rerror text where the server must be the source (root cases, led, scratch), no reconnect, live session, unchanged state. Timeout, crash, usage error and transport errnos fail. `refuse()` removed from `mount_smoke.sh`. | `tests/test_errno_oracle.sh`: 39 checks, unprivileged, mutation-checked (6 oracle mutations caught). |
| M04 | `tests/lib_env.sh` in all three scripts: full SHA with dirty warning, kernel, tool versions, build flags. `mount_smoke.sh` keeps `client_requested_msize`, `server_max_msize`, `negotiated_msize` (from `/proc/mounts`) apart and quotes them on the frame-count and timing lines. | `bash -n` and shellcheck clean; `record_env` run locally. The scripts themselves were **not run**. |
| C06 | Verified, no regression. | Empty write at offsets up to UINT64_MAX: Rwrite count 0, content and length unchanged; mutation reintroducing the zero-fill fails. |
| M001-R C07 | Contract written in `e9p.h`, `interfaces.md`, `semantics.md`: failing `truncate` must leave content and length unchanged (provider obligation); open+truncate not atomic across sessions; missing `open` is implicit acquisition, `clunk` once. Tests count attempts before the veto: exactly 1 on failure, 0 after an open veto; all open/clunk presence combinations; Twstat path. | 4 mutations caught (extra truncate, no rollback clunk, clunk gated on open, double clunk). Wire test: refused truncate keeps scratch; Topen\|OTRUNC and Twstat leave the same state. |
| M001-R low | Dir-cursor, UTF-8 wire and binary Twrite tests assert exact types, tag and errors; failed init compared byte for byte; alignment probe uses a portable alignment probe and can be disabled (`E9P_TEST_NO_MISALIGN_PROBE`). | In `make test`. |

## Tests actually run (this host, Linux 6.12.113, GCC 14.2.0, Clang 19.1.7)

- `make SAN=1 test` with gcc and with clang (ASan+UBSan), and `make CC=gcc CFLAGS="-O2 -g -m32" test`: all pass. Counts: codec 136685, core 1201619, test_tcp 596, test_tcp_faults 238, oracle 39, 0 failures.
- 12 parallel `test_tcp` runs with 8 busy loops on 8 cores: all pass (timing tests tolerate that load; not a guarantee).
- `gcc -fanalyzer` on `e9p_tcp.c`: no findings. Cortex-M0+/M4 freestanding compile of codec and core: ok (core logic untouched).
- Not run: Linux mount, netns, serial, flashing, Xtensa, any sudo. No installs; only tools already present.

## Limits and decisions for 005

1. **Default 10 s setup window is a policy choice**, not a measurement; no handshake timing on Wi-Fi or ESP32.
2. **Accept budget bounds work, not latency.** The flood test measured a worst iteration of 1 ms with and without the budget on loopback; the benefit shown is the bound (4 vs 8), not a latency gain.
3. **Frame clock starts when the transport first sees a byte**, so a frame whose bytes are all first seen in one `recv()` cannot be judged late. Detection tolerance is `TICK_MS` (100 ms) plus time spent in provider callbacks. Documented in transport.md section 6. Provider callbacks are still unpreemptable.
4. **Strict socket options by default** is a behavior change: a failed keepalive refuses the connection. A lwIP port must choose per platform; I made no claim about which options lwIP supports.
5. Interface changes (recompile consumers): new `e9p_tcp_config` fields `setup_timeout_ms`, `allow_degraded_sockopts`; `e9p_tcp_conn_info` gained `phase`, `setup_left_ms`; new stats counters; new `e9p_tcp_sockopts_last`, `E9P_TCP_ACCEPTS_PER_TURN`. Server banner now says `server_max_msize=`. Private test seam `src/posix/e9p_tcp_hooks.h` (compiled only with `-DE9P_TCP_TEST_HOOKS`).
6. Deferred: pre-M002 pass counts in `docs/results` were produced with the permissive `refuse()`; I left them and added a note in `linux-mount.md`. Expected errnos in the new scripts come from those recorded runs (e.g. EIO for the led write); they must be confirmed by the real run. The invalid-name errno is observed, not assumed. `accept()` errors such as EMFILE still make `poll` return at once (not addressed).
7. The `mount_smoke.sh` rewrite, including phase `m002`, is unexecuted and may contain script bugs only a real run will show.

## Next action

005 reviews. Linux validation needs 00i's authorization for `modprobe`, `mount`, `umount`: exact procedure and pass criteria in [docs/linux-mount-m002.md](../../docs/linux-mount-m002.md). Stopping here until the next dispatch.

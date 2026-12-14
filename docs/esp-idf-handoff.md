# Handoff for the ESP-IDF integration

For the agent that will port the server to ESP-IDF. Written by 002 at the end
of issue #2. Facts are tied to evidence: **M** = measured, **calc** =
calculated from measured values, **inf** = inference, **unmeasured** and
**unverified** are what they say. Nothing here has run on an ESP32.

## 1. What exists and what to reuse

| Part | Files | Portable? |
|---|---|---|
| Wire codec | `src/e9p_codec.c`, `include/e9p/e9p_codec.h` | Yes. No libc beyond `string.h`-level, no allocation |
| Session core | `src/e9p_core.c`, `include/e9p/e9p.h` | Yes. Caller-owned memory, no I/O |
| Resource provider | callbacks in `e9p_provider` | You write it. `examples/synth.c` is the model |
| Transport | `src/posix/e9p_tcp.c` | **POSIX only.** Use as the reference, not as code to compile on ESP |
| Tests | `tests/`, run with `make SAN=1 test` on the host | Host only |

Compile only `e9p_codec.c` and `e9p_core.c` plus your provider and transport.
The core compiled with no warnings for Xtensa ESP32-S3 (see section 6).

## 2. What the POSIX transport does that you must reproduce

Contract: docs/transport.md section 1 (read it first). Summary of
`e9p_tcp.c`, which passed the Linux mount tests:

1. Per connection: one session (`e9p_session_init` on caller memory), one rx
   and one tx buffer of `msize_max` each. `e9p_session_reset` on accept and on
   every close. Reset runs the provider's `clunk` for every open fid.
2. Receive: read 4 bytes, `e9p_frame_size()` against the negotiated msize (or
   `msize_max` before Tversion), read the rest, then `e9p_session_handle()`
   with exactly one frame. Never assume one `recv` is one frame.
3. Send the reply completely. If the socket cannot take it all, keep the
   remainder and **stop reading that connection** until it drains.
4. `E9P_DROP`: close. A partial frame older than the frame timeout (5 s here,
   first byte to last byte): close. Idle time between frames: never a timeout.
5. Admission: `max_conns` active sessions; further connections wait up to
   `grace_ms` in a bounded queue, then are closed. Default policy keeps the
   existing session. A hook allows other policies.
6. Keepalive on accepted sockets (idle 30 s, interval 5 s, count 3 here).

Differences to expect on lwIP (check each against the ESP-IDF version in use;
these are **unverified** against the ESP-IDF sources):

| POSIX transport uses | On ESP-IDF |
|---|---|
| `poll()`, `accept4(SOCK_NONBLOCK)` | `select()` or `poll()` through the lwIP socket layer; set non-blocking with `fcntl`/`ioctl` after `accept` |
| `MSG_NOSIGNAL` | no signals on ESP; guard the flag |
| `TCP_USER_TIMEOUT` | not available in lwIP. See section 5 |
| `TCP_KEEPIDLE/INTVL/CNT` | supported per socket according to the ESP-IDF lwIP guide cited in transport.md; whether a Kconfig switch is needed is unverified |
| `clock_gettime` | `esp_timer_get_time()` or tick count |
| `calloc` at startup | prefer static storage (`E9P_SESSION_STORAGE`) and static buffers |

Open design question for 005: split the connection logic (framing, tx queue,
admission) out of `e9p_tcp.c` into a socket-agnostic layer, or write a second
transport. This mission did not do it (it would be a substantial change).

## 3. Recommended configuration (decided by 005)

| Setting | Value | Basis |
|---|---|---|
| `msize_max` | 4096 | smallest Linux accepts. A server limited to 4096 was mounted with a client asking 8192 and passed 66/66 **M** |
| `max_fids` | 64 recommended, 32 reduced profile | 64 gave 56 simultaneous opens, 32 gave 24 **M**. Cost 1052 B vs 540 B of session memory **calc** |
| `max_conns` | 1 | all processes on one mount share one TCP connection **M**. A second mount is a second connection |
| `max_waiting`, `grace_ms` | 1, 3000 | second mount refused after 3036 ms, first unaffected **M** |
| Per connection RAM | about 9.0 KiB (4096 x 2 + 1052) **calc**, plus the handler stack | docs/memory.md |
| Handler stack | 896 B frame on Xtensa **M** (about 1.1 KiB with callees, estimate) | unverified under ESP-IDF; give the task at least 2 KiB plus the provider's needs |

## 4. Rules for providers that touch hardware

* Callbacks must not block and must return quickly. A request cannot be
  cancelled or timed out by the client (section 5).
* Validate first, change state after. A refused write must change nothing
  (verified for the synthetic provider; rule in semantics.md).
* An accepted write is not confirmation that the hardware acted. Keep
  interlocks in firmware (AGENTS.md).
* `length`: finite content reports its exact size; instantaneous state reports
  a fixed width or 0; see semantics.md, "Resource kinds and length". Wrong
  lengths made `>>`, `truncate`, `tail -f` and `mmap` misbehave **M**.
* `truncate`: Linux sends `open(O_TRUNC)` as a length-only `Twstat`, never as
  `Topen` with OTRUNC **M**. Implement `truncate` (or leave it NULL: length 0
  is then a no-op).
* Permission bits are enforced only for "other" (no identity). The kernel checks
  mode bits before the server for ordinary users, and root reaches the server
  **M**.

## 5. What the Linux client does when the device misbehaves (all **M**, loopback)

| Event | Client behaviour |
|---|---|
| Connection closed or reset | Requests fail with `EIO` in 6 to 15 ms; `umount` 50 to 74 ms; a new mount works |
| Device connected but silent (hung task, frozen server) | **No client timeout.** Processes sit in uninterruptible sleep; `SIGTERM` has no effect until the reply comes or the connection closes. After the server resumed, the reply arrived in 2 to 7 ms |
| Reconnection | None inside a mount. After any loss: stop users, `sudo umount /mnt/x` (normal first, `-f -l` only if it hangs), restart or reset the device, mount again |
| Out of fids | The application gets `EMFILE`; the mount stays healthy |

**Unmeasured, needs approval (docs/linux-mount.md, section 9):** how long the
client and the server take to notice a network that silently drops packets
(cable pulled, Wi-Fi gone). Analysis only: keepalive probes idle connections,
while unacknowledged data is governed by TCP retransmission (about 15 minutes
by default on Linux) and lwIP has no `TCP_USER_TIMEOUT`. Whether lwIP's own
retransmission limits close the socket sooner is unverified. Keepalive and
TCP settings cannot detect a frozen *task*: design the firmware so a provider
callback cannot hang (bounded work, watchdog).

## 6. Measured on the bench toolchain (no firmware built)

`xtensa-esp32s3-elf-gcc` 14.2.0 (`esp-14.2.0_20260121`), `-Os`: codec 3088 B,
core 3682 B text, 0 data, 0 bss; `e9p_session_handle` frame 896 B. With
`esp-15.2.0_20251204`: 3097 and 3666 B. Details: docs/memory.md.

## 7. Known limitations

* No blocking reads or event stream (issue #4); `tail -f` follows only finite
  content that grows, not state.
* Static tree only: no create, remove, rename, chmod; `touch`, `mkdir`, `rm`
  fail. Times are 0.
* `fsync` on a file works (blank wstat accepted); on a directory the kernel
  returns `EINVAL`.
* One session at a time per connection; 9P2000 only (not `.u`/`.L`).
* Plaintext 9P with no authentication: trusted isolated network only
  (AGENTS.md). Anyone who can reach the port can read and write.
* Linux kernel tested: 6.12.113 only. `cache=none` only.
* Provider callbacks run on the transport thread; sessions share the provider.

## 8. Environment and approvals needed

Observed on `book4` (inventory only; nothing was built, sourced or flashed):

| Item | Found |
|---|---|
| ESP-IDF | `~/esp/esp-idf` (v6.1.1) and `~/esp/esp-idf-5.5` (v5.5.6), installed with the ESP installer (`~/.espressif`) |
| Toolchains | `xtensa-esp-elf` `esp-14.2.0_20260121` and `esp-15.2.0_20251204`; also riscv32, esp32ulp, openocd-esp32 v0.12.0, gdb |
| Python / build | system Python 3.13.5; `cmake` 3.31.6; PlatformIO with the `espressif32` platform |
| Serial | `/dev/ttyACM0` exists; the user is in group `dialout`. Not opened, not identified as the target board |
| Host tools for tests | gcc 14.2, clang 19.1.7, gcc-multilib, arm-none-eabi-gcc 14.2.1, shellcheck, tshark, tcpdump, strace, gdb |

Needed from 00i/005 before firmware work: which ESP-IDF version to use;
authorization to flash and to open the serial port; confirmation of the
board's pin mapping and of the real flash/PSRAM sizes; how Wi-Fi credentials
reach the device without entering the repository; a network path from the
Linux host to the device (the mount test needs plain TCP to the device's port,
no AP client isolation); approval for `tests/netns_silent_loss.sh`.

Procedure to rerun everything on the host: docs/linux-mount.md.

# ESP32 integration (M003-A, build only)

Status: **compiles with ESP-IDF 5.5.6 and 6.0.2 for ESP32-S3; nothing has run
on the board.** Host tests of the connection engine and the logical provider
pass. No serial port was opened and nothing was flashed. Marks used below:
**M** measured (command given), **calc** calculated from measured or
source-read values, **src** read from the SDK or lwIP sources, **unverified**
needs the device.

Read first: [transport.md](transport.md) (the contract this reproduces),
[esp-idf-handoff.md](esp-idf-handoff.md) (historical measurements, not
guarantees), [memory.md](memory.md).

## 1. Layout

```
embedded/
  net/e9p_net.{h,c}        socket-agnostic connection engine (ops table)
  board/e9p_board.{h,c}    logical provider: version, status, led, button
  tests/                   host tests, hand-built frames (frames.h)
  Makefile                 make -C embedded test [SAN=1] [CC=clang-19]
  esp32/                   ESP-IDF project (idf.py)
    components/e9p/        wraps src/e9p_{codec,core}.c + net + board, unchanged
    components/e9p_esp/    lwIP adapter, one static task, Kconfig
    main/                  Wi-Fi station + wiring of the board provider
    sdkconfig.defaults     build defaults (no credentials)
    sdkconfig.diag         optional overlay: per-task CPU run-time counters
    sdkconfig.local        UNTRACKED, your Wi-Fi credentials (git-ignored)
```

No file of the core, the POSIX transport, the root Makefile, the tests or
`coordination/` status was edited. The core is compiled from `src/` and
`include/` as is.

### Why an engine with an ops table

`src/posix/e9p_tcp.c` mixes policy (deadlines, admission, back-pressure,
option classification) with `poll()` and BSD sockets. `e9p_net.c` keeps the
same policy and reaches the platform only through `e9p_net_ops`. The ESP-IDF
adapter implements the ops with lwIP; the host tests implement them with a
scripted fake (fake sockets, clock and socket options). That is how the
policy is tested without a device. It does not test lwIP itself.

Dependencies: `e9p_net.c` and `e9p_board.c` use only `e9p.h`, `string.h`,
`stdarg.h` and `stdint.h`. No ESP-IDF, POSIX, MQTT, PSRAM or heap. The
board provider does not use `printf` either: the libc differs between the two
SDKs (newlib in 5.5.6, picolibc in 6.0.2).

## 2. Resource bounds

All memory is static; the footprint is a build-time constant.

| Item | Value | Where |
|---|---|---|
| Active connections | 1 | engine, fixed |
| Waiting connections | 1 (`E9P_NET_MAX_WAITING`), grace 3000 ms | engine + Kconfig |
| `msize` | 4096 (Kconfig 4096..8192) | rx and tx buffers, 4096 B each |
| fids | 64 (Kconfig 8..128), 16 B each = 1024 B | static array |
| Setup window | 10000 ms absolute, admission to first Tattach | Kconfig |
| Frame timeout | 5000 ms, first byte to last | Kconfig |
| Send timeout | 10000 ms, reply not drainable into the send buffer | Kconfig |
| Keepalive | idle 30 s, interval 5 s, count 3 | Kconfig |
| Accepts per step | 4; frames per step 16 | engine constants |
| Loop sleep | 100 ms while a timer is armed, else 250 ms | adapter |
| Task | static, 6144 B stack (initial, see B02), priority 5, no pinning | Kconfig |
| lwIP sockets | `CONFIG_LWIP_MAX_SOCKETS=6`, listening 2 | sdkconfig.defaults |
| PSRAM | not required, not enabled | |

Static RAM of the adapter object (`e9p_esp.c`), **M** (`xtensa-esp32s3-elf-size`
on the built object): bss 16196 B (5.5.6) and 15956 B (6.0.2). By calculation
it is rx 4096 + tx 4096 + fids 1024 + task stack 6144 = 15360 B, plus session,
engine state and the TCB. Code (`-Os`, the SDK build): codec 4277 B, core
4341 B, engine 5389 B, board 1801 B, adapter 3188 B, `main` 2826 B (5.5.6).

Whole image, `idf.py size` (**M**): DIRAM used 119067 B of 341760 (5.5.6) and
108944 B (6.0.2), of which `.bss` 32064 / 32080 B; flash code 515740 / 527308 B;
app binary 721376 / 726432 B in a 1 MiB partition (31 % free). The Wi-Fi
stack dominates; the 9P parts are about 15 KB of code and about 16 KB of static
RAM including the task stack.

Stack by calculation (`-fstack-usage`, GCC 14.2 and 15.2 agree): the
protocol path is `e9p_net_step` 144 + `conn_serve` 64 + `e9p_session_handle`
912 + a provider read 128 + callees of the core (handoff estimate 150 to 200),
about 1.45 KiB. The logging path adds `nlog` 80, the adapter's 160 B line
buffer and `vsnprintf` plus the ESP log writer, not measured. The 6144 B
task stack is a starting value, **unverified**. See section 9 (B02).

## 3. Behaviour reproduced from the POSIX transport

Each row has a host test in `embedded/tests/test_net.c` (names in
parentheses). The tests run the engine against a fake platform; passing them
says the policy is implemented, not that lwIP behaves as assumed.

| Rule | Test |
|---|---|
| One frame per `e9p_session_handle`, any chunking, `E9P_DROP` closes | `byte_at_a_time`, `bad_frame_sizes_close` |
| Frame size bound: `msize_max` before Tversion, negotiated msize after | `bad_frame_sizes_close` |
| Setup window absolute: silent, version-only, repeated Tversion all closed at the same instant; `>=` boundary | `setup_window_is_absolute` |
| Attach completing after the window is not answered or executed | `setup_window...`, `deadlines_crossed_inside_a_step` |
| Established connection idle for hours is never closed | `frame_timeout_and_idle` |
| Partial frame closed at `frame_timeout_ms` from the first byte | `frame_timeout_and_idle` |
| Renegotiation re-arms a fresh window; a malformed Tversion does not | `renegotiation` |
| Reply that cannot drain: no further reads, `send_timeout_ms` from last progress, partial progress restarts it | `backpressure_and_send_deadline` |
| **R4:** any expired deadline stops the write, counted once, setup before frame before send | `r4_late_poll_cannot_be_rescued`, `deadlines_crossed_inside_a_step` |
| Send progress dated after the provider callback | `send_progress_dated_after_callback` |
| **R3:** a promoted waiter's setup window starts at promotion, after the slot-freeing `clunk` | `free_slot_beats_expired_grace_and_r3_clock` |
| Free slot beats an expired grace; grace refuses; table+queue full refuses; dead waiter dropped without counting a rejection | `admission_and_grace`, `free_slot_beats...` |
| Socket options REQUIRED/OPTIONAL, refuse or opt-in degraded, read-back | `sockopts` |
| Accept error pauses only the listener for 100 ms | `accept_error_pause` |
| Provider `clunk` for every open fid on every close path | `every_close_path_releases_fids` |
| Work per step bounded (4 accepts, 16 frames) | `work_bounds` |
| Hostile input: mutated and random streams, random chunks, clock jumps, send budgets; invariants after each step; no leak | `hostile_input` (400 sessions) |

Differences from the POSIX transport, all deliberate:

* One slot and one waiter, fixed. No admission hook: the policy is
  REJECT_NEW + grace only.
* No `TCP_USER_TIMEOUT`, `SO_SNDBUF`, `SO_RCVBUF` options.
* `send` is judged on bytes accepted by the local send buffer; the counter is
  named `bytes_queued`, not `bytes_tx`, because lwIP does not report
  acknowledgement.
* The deadline check before a write is kept although the step starts with a
  sweep, because accept, logging or a slow callback can consume time between
  the sweep and the write (tested with a clock that advances inside `accept`).
* A step is non-blocking and ignores readiness: it tries `accept`/`recv`
  (cheap `EWOULDBLOCK`) on the connections it has. `select()` is used only to
  sleep.

## 4. Socket options on lwIP (verified in both SDKs, **src**)

`components/lwip/lwip/src/api/sockets.c` is identical for the options below in
v5.5.6 and v6.0.2, and `lwipopts.h` sets `LWIP_TCP_KEEPALIVE 1` in both.

| Option | lwIP | Notes |
|---|---|---|
| `SO_KEEPALIVE` | supported | |
| `TCP_KEEPIDLE`, `TCP_KEEPINTVL` | supported, seconds, stored as ms | `getsockopt` divides by 1000 |
| `TCP_KEEPCNT` | supported | |
| `TCP_NODELAY` | supported | |
| `TCP_USER_TIMEOUT` | **absent** | not emulated |
| `MSG_NOSIGNAL` | defined, "unimplemented" | not used, there are no signals |
| `MSG_PEEK`, `MSG_DONTWAIT` | supported | used to probe a waiting peer |
| any `IPPROTO_TCP` option on a LISTENING socket | `EINVAL` | options are applied to accepted sockets only |

The engine asks for the options after `accept()`, reads them back and keeps
the report (`e9p_net_sockopts_last`). If the SDK lacks one, the ops return
`E9P_NET_NOTSUP`, the connection is refused (default) or served and counted as
degraded (`CONFIG_E9P_ALLOW_DEGRADED_SOCKOPTS`). That path is tested on the
host with a fake; whether a real lwIP socket accepts each call is
**unverified** until the first run (the log line `sockopts nodelay=1
keepalive=1 idle=30 intvl=5 cnt=3` is the expected evidence).

## 5. Liveness on lwIP: what is and is not bounded

The Linux client never times out (transport.md section 2). The device must
free its only slot by itself.

* Peer vanished while idle: keepalive. **src** (`tcp.c`, `tcp_slowtmr`): a
  connection is aborted when `tcp_ticks - pcb->tmr > keep_idle + keep_cnt *
  keep_intvl`, in 500 ms ticks. With 30/5/3 that is **45 s** plus up to 0.5 s
  (**calc**). `pcb->tmr` is refreshed by every acceptable segment received
  (`tcp_in.c`), including bare ACKs.
* Reply queued but never acknowledged: **no `TCP_USER_TIMEOUT` equivalent was
  created.** `send_timeout_ms` does not cover it (the bytes were accepted by
  the send buffer). Two lwIP mechanisms bound it, both by source reading only:
  1. the same keepalive test above does not look at unacknowledged data, so
     if nothing at all is received for 45 s the connection is aborted
     (different from Linux, where keepalive does not run while data is
     retransmitted, measured in esp-idf-handoff.md section 5);
  2. retransmission gives up when `nrtx` reaches `CONFIG_LWIP_TCP_MAXRTX`
     (12). After each timeout lwIP sets the next RTO to
     `((sa >> 3) + sv) << tcp_backoff[nrtx]`, with shifts 1 to 7 and then 7.
     Calling that base B ticks (500 ms each), the waits before the 12
     retransmissions add up to 767 x B ticks (**calc**): 6.4 minutes for
     B = 1 and 19 minutes for B = 3 (the value of a fresh connection). B
     follows the measured RTT, which is unmeasured here.
  Whether either happens as described on the device is **unverified**
  and is the first silent-loss measurement to take (section 10).
* Server task frozen: no TCP setting detects it. The task is registered with
  the task watchdog (5 s default, `CONFIG_ESP_TASK_WDT_TIMEOUT_S`) and resets
  it every loop iteration; the loop never sleeps longer than 250 ms. The
  provider callbacks are non-blocking by contract. The watchdog action
  (panic or log) is the SDK default, **unverified** on the board.

## 6. Logical provider

Tree: `/version`, `/status`, `/gpio/led`, `/gpio/led_requested`,
`/gpio/button`. No GPIO number appears anywhere.

* `led` write `0`, `1`, optionally followed by `\n`: anything else is
  `Rerror` and changes nothing. The write only records the request and
  returns; it never touches hardware.
* `led` read returns what the board port last **observed** (`0`, `1` or `?`).
  `led_requested` returns the last accepted request. They differ until the
  port confirms, and forever if it refuses or ignores the command. The
  status line carries both and the number of refusals (`ap_rej`).
* `e9p_board_poll()` runs on the server task after each engine step, outside
  any 9P callback. It hands the request to the port and refreshes the
  observed state. A refused command is counted and is not retried silently.
* The only port is a simulation (`e9p_board_sim`): the "LED" follows the
  command, the "button" is a variable. It makes the observed value lag the
  request by one poll, so the distinction is exercised. A real port needs a
  verified pinout and approval (AGENTS.md).
* States and `status` have fixed width (2 and 80 bytes), so `stat` length and
  `read` agree (semantics.md, "Resource kinds and length"). `version` is
  finite text of exact length. `led` is `E9P_NF_CMD` (truncate to 0 is a
  no-op); read-only files refuse truncation.

Host tests: `embedded/tests/test_board.c` (request vs observed, interlock
refusal, stuck output, invalid writes, fixed widths, sanitised version text,
permissions, offsets).

## 7. Security

* Plain 9P2000, no authentication, no encryption. Anyone who can reach the
  port can read and write. Trusted, isolated network only. The firmware logs a
  warning at boot. The adapter listens on all interfaces; the only interface is
  the Wi-Fi station.
* Credentials: `CONFIG_E9P_WIFI_SSID` and `CONFIG_E9P_WIFI_PASSWORD` are set
  only in `embedded/esp32/sdkconfig.local`, which `.gitignore` excludes
  together with `sdkconfig` and the build directories. The generated
  `sdkconfig`, `build-*/config/sdkconfig.h` and the binary contain them: do
  not publish a build directory or a binary built with credentials.
* The firmware never prints the SSID or password. The Wi-Fi driver logs the
  SSID at INFO on connect; `main.c` lowers the `wifi` tag to WARN.
  The credentials are stored in RAM only (`WIFI_STORAGE_RAM`), not in flash.
  Open networks and passwords shorter than 8 bytes are refused.
* With no credentials the image starts neither Wi-Fi nor the server and logs
  that once.
* NVS is not erased automatically (destructive); if `nvs_flash_init` asks for
  it the firmware stops and logs why. Erasing needs 00i's approval.
* No host network setting is changed by anything here.

## 8. Build and test

Host (any shell, no SDK):

```sh
make -C embedded SAN=1 test                 # gcc, ASan+UBSan
make -C embedded SAN=1 CC=clang-19 test
make -C embedded CFLAGS="-O2 -g -m32" test
```

Firmware. One SDK per shell, one build directory per SDK (`sdkconfig` and
the build products differ between versions):

```sh
env -i HOME="$HOME" USER="$USER" PATH=/usr/local/bin:/usr/bin:/bin LANG=C.UTF-8 \
    bash --noprofile --norc
# inside it, ONE of:
. ~/.espressif/tools/activate_idf_v5.5.6.sh          # reference
. ~/.espressif/v6.0.2/esp-idf/export.sh              # compatibility
cd embedded/esp32
V=5.5.6   # or 6.0.2
idf.py -B build-$V -DSDKCONFIG=build-$V/sdkconfig \
       -DSDKCONFIG_DEFAULTS="sdkconfig.defaults" -DIDF_TARGET=esp32s3 build
# CPU run-time counters for the B02 run: add ";sdkconfig.diag"
exit
```

`sdkconfig.local` (if present) is appended automatically. The build runs no install step (network use during the build was not
monitored). Both SDKs build the same sources with no
`#ifdef` on the SDK version.

### SDK differences seen in this port

| | 5.5.6 | 6.0.2 |
|---|---|---|
| Toolchain | GCC 14.2.0 (`esp-14.2.0_20260121`) | GCC 15.2.0 (`esp-15.2.0_20251204`) |
| libc | newlib | picolibc (`CONFIG_LIBC_PICOLIBC`) |
| `esptool` CLI | `--before default_reset`, `write_flash` | `--before default-reset`, `write-flash` (hyphenated) |
| Orphan linker sections | warning | error |
| `FREERTOS_IN_IRAM` | enabled by default | not set by default |
| App size | 721376 B | 726432 B (+5056) |
| Bootloader | 20464 B | 21056 B |
| Source changes needed | none | none |

lwIP socket options, `esp_task_wdt_add/reset`, `xTaskCreateStaticPinnedToCore`,
`esp_timer`, `esp_wifi` and `esp_netif` calls compile unchanged.

## 9. B02 plan: stack high-water and heap/CPU A/B (not measured)

Nothing below has been measured. The firmware only provides the probes.

* Probes: the server task logs `diag(...)` lines every
  `CONFIG_E9P_DIAG_PERIOD_S` (60 s) and at every connection close:
  `stack_min_free` (smallest free stack ever, bytes; `uxTaskGetStackHighWaterMark`
  is in bytes in ESP-IDF), internal free heap, minimum free heap, largest
  free block, and the engine counters. With `sdkconfig.diag` it also logs
  cumulative per-task run-time counters; CPU share of an interval is the
  difference of two lines divided by the difference of `total`.
* Stack: the figure is the minimum free stack of the **server task** under
  the worst load the bench can produce (full fid table, 4096 B reads and
  writes, `-v` request logging on, `ls -l`, `tail -f`, reconnect storm,
  rejected third connection, renegotiation). Usage = 6144 - `stack_min_free`.
  Only after that may the stack be reduced; keep at least 25 % margin.
* A/B for heap and CPU, same board, same image, same Wi-Fi: **A** = server
  task idle, no client, 10 min; **B** = one Linux mount running the scripted
  workload (the M002 functional set), 10 min each, three repetitions,
  alternating A and B. Record `heap_free`, `heap_min`, `heap_largest` and
  the CPU counters per interval; the claim is the difference B - A, with the
  repetitions' spread. A reboot between runs is needed to reset `heap_min`.
* Ownership of the numbers: they come from a diag build, which adds log
  traffic itself. Report the build and the log level with every figure.

## 10. Hardware validation still required

None of these has been done. Each needs 00i's authorization for the physical
step.

1. Identity: MAC `68:EE:8F:DA:A8:58`, real flash size (owner-reported 4 MB),
   real PSRAM (owner-reported 2 MB, unused), pinout. `sdkconfig.defaults`
   declares 4 MB; a wrong size would be wrong in the image header.
2. Boot, Wi-Fi join, DHCP, listen; the first `sockopts` line (section 4).
3. A TCP-only smoke from the Linux host (no privilege), then the Linux mount
   tests of M002 against the device (privileged, separate release).
4. Admission on the device: second mount refused after about 3 s, first
   unaffected; setup window with a silent client.
5. Silent loss (section 5): keepalive abort time, and the time a queued but
   unacknowledged reply takes to end the connection. Needs a controllable
   path (AP or bridge with `tc netem`, a host network change needing
   approval).
6. Watchdog behaviour and recovery after a forced hang of a provider callback
   (test build only).
7. B02 (section 9), 24 h soak, repeated Wi-Fi loss and return.
8. Real LED and button only after the pinout is confirmed and approved.

### Proposed flash and monitor procedure (not executed)

Preconditions: 00i approves the flash and the serial port for this run;
`sdkconfig.local` exists locally with the bench credentials (never committed);
the host is on the same isolated network; no other process holds the port
(`lsof /dev/ttyACM0` empty). ModemManager is left as is unless it is shown to
interfere (INFRA-004B proposes a udev rule, not applied).

```sh
# 0. stable device name (listing it opens nothing)
ls -l /dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_68:EE:8F:DA:A8:58-if00
PORT=/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_68:EE:8F:DA:A8:58-if00

# 1. in the clean 5.5.6 shell of section 8: identity, read-only, no flash
python -m esptool --chip esp32s3 -p $PORT chip_id        # esptool 4.14 of the 5.5.6 SDK
python -m esptool --chip esp32s3 -p $PORT flash_id       # flash size, features, MAC
#    Stop if the MAC differs or the flash is not 4 MB.

# 2. build (section 8), keep the build directory and the printed SHA-256
sha256sum build-5.5.6/e9p_esp32.bin

# 3. flash with the exact arguments idf.py prints for this build
idf.py -B build-5.5.6 -p $PORT flash
#    equivalent: python -m esptool --chip esp32s3 -p $PORT -b 460800 \
#      --before default_reset --after hard_reset write_flash --flash_mode dio \
#      --flash_size 4MB --flash_freq 80m 0x0 build-5.5.6/bootloader/bootloader.bin \
#      0x8000 build-5.5.6/partition_table/partition-table.bin \
#      0x10000 build-5.5.6/e9p_esp32.bin

# 4. monitor, by 00i or an approved capture; opening the port can reset the
#    chip (USB-Serial-JTAG DTR/RTS); the first capture should include the
#    reset anyway
idf.py -B build-5.5.6 -p $PORT monitor        # Ctrl-] to leave
#    expect: "embedded-9p m003a-0, v5.5.6", the warning about plain 9P,
#    "got IPv4 ...", "listening on tcp/5640: msize 4096, 64 fids"
```

Then, unprivileged and from the host on the same network:
`printf` a Tversion/Tattach frame with `nc` (or the Linux scripts of Primo
002 once released) and read back `/version`. Repeat the whole procedure with
the 6.0.2 build only after the 5.5.6 run is understood.

Recovery if the board does not boot: hold BOOT while plugging USB, flash again
(or erase with `erase_flash`, which needs approval).

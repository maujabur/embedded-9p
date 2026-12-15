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
  tests/                   host tests, hand-built frames (frames.h), host_server.c
                           (engine + board over real loopback TCP), test_smoke.sh
  tests/mutants/           mutation check: *.patch + run.sh (bash, git, make, cc)
  tools/smoke9p.sh         unprivileged 9P smoke: walk/open/read/stat, validated
  board/e9p_ws2812.{h,c}   WS2812 policy: pin list, order, cap, spacing (portable)
  Makefile                 make -C embedded test [SAN=1] [CC=clang-19]
  esp32/                   ESP-IDF project (idf.py)
    components/e9p/        wraps src/e9p_{codec,core}.c + net + board, unchanged
    components/e9p_esp/    lwIP adapter, one static task, Kconfig
    components/e9p_led/    onboard WS2812 over RMT (the transmission only), Kconfig
    main/                  Wi-Fi station + wiring of the board provider
    sdkconfig.defaults     build defaults (no credentials)
    sdkconfig.diag         optional overlay: per-task CPU run-time counters
    sdkconfig.local        UNTRACKED, your Wi-Fi credentials (git-ignored)
    tools/build.sh         private, verified, new-directory build, then freeze
    tools/freeze.sh        frozen images + manifest (the thing that gets flashed)
    tools/flash.sh         flashes the frozen images only; dry run by default
    tools/clean.sh         deletes one build.sh directory, frozen files included
    tools/test_tools.sh    freeze/flash tests with a fake build and fake esptool
    tools/test_config.sh   credential add/change/remove tests (needs an SDK)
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
* **R4 is enforced inside the send loop.** Every `send()` is preceded by a
  judgement of setup, frame and send deadlines with a fresh clock, so time
  spent in a log callback, a slow provider, an interrupted send or a partial
  send cannot let a late byte out (M003-A review: with per-request logging,
  19 bytes of an Rversion were written after the setup window; tests
  `r4_every_send_is_judged`, `r4_late_poll...`, `deadlines_crossed...`). The
  reason is chosen once (setup, frame, send) and counted once.
* A frame in progress is recognised by `rx_have > 0`, not by a non-zero start
  time, so a clock whose origin is 0 still times out a partial frame
  (`clock_origin_zero`, which also reruns the main timing tests at origin 0).
* The waiting connection is never selected on. A queued Tversion keeps its
  socket readable, so waiting for readability would return at once for the whole
  grace period. The engine reports `waiter_present` only, keeps a timer armed
  and probes it with `MSG_PEEK` on each tick (at most 100 ms apart)
  (`waiter_is_probed_not_selected`).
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

## 6. Logical provider and the LED

Tree: `/version`, `/status`, `/gpio/led`, `/gpio/led_requested`,
`/gpio/led_applied`, `/gpio/button`. No GPIO number appears in the provider.

**Three LED layers, never merged** (AGENTS.md: accepted is not executed):

| File | Layer | Meaning | Set by |
|---|---|---|---|
| `led_requested` | requested | the last accepted 9P write | the provider, in the write callback; touches nothing |
| `led_applied` | applied | the board port took the command and **finished applying it**. For the WS2812 port: the RMT transmission completed. "Sent", not "lit". `?` before the first application and after a failed one (the output may be in any state) | `e9p_board_poll()`, from the port's `apply_led` |
| `led` | confirmed | what an **independent** physical measurement reports. `?` when there is none | `e9p_board_poll()`, from the port's `confirm_led` |

The 9P-visible meaning of `led` read changed in M003-C: it used to be the
"observed" state of the simulation, and it is now the confirmed state. On the
onboard WS2812 there is no read-back and no sensor, so **`led` is `?` forever**
there. A completed transmission is not optical confirmation, and nothing in the
code turns one into the other: the WS2812 port has `confirm_led = NULL`, and
a confirmation is never read in the same poll that applied a command. Requests
queued, applied, refused, retried and failed are all visible:

* `led` write `0`, `1`, optionally followed by `\n`: anything else is `Rerror`
  and changes nothing. The write only records the request.
* `e9p_board_poll()` runs on the server task after each engine step, outside
  any 9P callback. The port's answer is one of: started (`APPLY_PENDING`: the
  value is remembered, nothing else starts until `apply_poll` reports OK or
  FAILED, and only that outcome changes `applied`); applied (`APPLY_OK`); not now,
  rate limit (`APPLY_RETRY`: stays pending, not counted); refused before
  touching the output (`APPLY_REFUSED`: counted in `ap_rej`, applied layer
  unchanged, not retried); tried and failed (`APPLY_FAILED`: counted, applied
  becomes `?`, not retried silently).
* The status line carries all three layers: `led_req= led_app= led_cnf=`, the
  output health `out=` and `ap_rej`. A disagreement between applied and confirmed (a stuck output seen by
  a sensor) is visible side by side.
* States and `status` have fixed width (2 and 96 bytes), so `stat` length and
  `read` agree (semantics.md, "Resource kinds and length"). `version` is finite
  text of exact length. `led` is `E9P_NF_CMD` (truncate to 0 is a no-op);
  read-only files refuse truncation, `led_applied` and `led_requested` are 0444.
* The simulation port (`e9p_board_sim`, used when `CONFIG_E9P_LED_ENABLE` is
  off and by the host tests) can model a sensor, refusals, failures, a stuck
  output and a busy port. Its "applied" is simulated.

### Onboard WS2812 (M003-C)

`embedded/board/e9p_ws2812.{h,c}` holds the portable policy; component
`embedded/esp32/components/e9p_led` supplies the RMT transmission. Reference
for the bench unit: Waveshare ESP32-S3-Zero, WS2812 on **GPIO21**
([vendor page](https://www.waveshare.com/wiki/ESP32-S3-Zero)), the board
having been identified by 00i. That is a reference, **unverified on the unit**
until the first physical run. Everything below is Kconfig ("Embedded 9P onboard
LED"), not code:

| Setting | Default | Notes |
|---|---|---|
| `E9P_LED_ENABLE` | y | off = simulation port |
| `E9P_LED_GPIO` | 21 | runtime pin policy below |
| `E9P_LED_ORDER_*` | GRB | GRB, RGB, RBG, GBR, BRG, BGR |
| `E9P_LED_ON_R/G/B` | 255, 255, 255 | the colour of logical "on" before the cap |
| `E9P_LED_BRIGHTNESS_CAP` | 16 | ceiling for every channel; 0 refuses every "on" |
| `E9P_LED_MIN_INTERVAL_MS` | 20 | between frames; never below 1 ms in code |
| `E9P_LED_TX_TIMEOUT_MS` | 20 | submission to observed completion; exceeded = isolated until reboot |

Interlocks, all in the portable code and tested on the host:

* **Pin policy**: allowed 1, 2, 4..18, 21, 38..42, 47, 48. Refused: 0 (BOOT),
  3, 45, 46 (strapping), 19 and 20 (USB, the console and flashing path),
  22..25 (not on the chip), 26..32 (in-package flash and PSRAM), 33..37
  (PSRAM, reserved), 43 and 44 (UART0), and anything outside 0..48. A refused
  pin is logged once at start and every request is refused (counted); the pin
  is never driven.
* The pin and the RMT channel are **not touched until the first request**:
  booting the image drives nothing.
* Brightness cap, frame spacing from the observed completion (which also
  guarantees the reset time: 50 us to 280 us depending on the datasheet
  revision).
* **Transmission (M003-D).** The frame lives in the static `e9p_ws2812` object
  (internal RAM, never a stack) and is written only when nothing is in flight.
  `rmt_transmit()` is always called with `queue_nonblocking = 1` on a channel of
  `trans_queue_depth = 1`, and never while a transmission is pending, so it
  cannot wait. `rmt_tx_wait_all_done()` is not used: the `on_trans_done`
  interrupt callback counts completions and the server task polls the count.
  The completion of transmission *n* can only finish application *n*; a newer
  request waits and is sent afterwards.
* **Isolation.** A transmission not seen complete `E9P_LED_TX_TIMEOUT_MS` (20)
  after submission, a failed submission, a channel that cannot be created, or a
  completion count out of step isolates the LED output **until reboot**:
  nothing more is submitted, the channel is neither disabled nor deleted nor
  reused (the driver may still own the descriptor and the buffer, which stays as
  it was), every later request is refused and counted (`ap_rej`), `led_applied`
  is `?`, `status` shows `out=I`, and the log has one `ISOLATED` error line. A
  completion arriving after that is counted as late, logged once as a warning,
  and changes nothing. There is no automatic recovery, by choice: a safe reuse
  of the channel would need proof that the driver released the descriptor.
* **Timing of the check.** Timeout and completion are judged when the server
  loop polls the board, at most one loop period apart (250 ms idle, 100 ms with
  a timer armed). A timeout is therefore detected 20 ms to about 270 ms after
  submission; a completion that is already there when the loop looks is
  accepted even if the loop looked late. `status` shows `out=P` while a frame is
  in flight, `U` when usable, `I` when isolated, `-` with no output.
* Timing: RMT at 10 MHz, 0.4/0.8 us and 0.8/0.4 us per bit, line idle low. These
  are the nominal WS2812B values as I know them; the datasheet could not be read
  here (the linked file is a PDF) and the part on the board is unconfirmed. The
  first physical run is the check.

No dependency was added: `esp_driver_rmt` is part of both SDKs, and the API
used (`rmt_new_tx_channel`, `rmt_new_bytes_encoder`, `rmt_transmit`,
`rmt_tx_wait_all_done`) is the same in 5.5.6 and 6.0.2 (checked by building
both). A later independent confirmation (light sensor, camera, attested
observation) plugs in as `confirm_led` of another port, without touching the
provider: see the proposal in `coordination/proposals/`.

Host tests of the real adapter: `embedded/tests/test_led_adapter.c` compiles
`components/e9p_led/e9p_led.c` unchanged against fake ESP-IDF headers
(`tests/fake_idf/`) and a fake RMT driver (`tests/fake_rmt.c`) that models one
descriptor, blocking when `queue_nonblocking` is 0, and completion by
interrupt. Cases: normal cycle, timeout followed by OFF, a completion that never
comes (8 minutes of polls), a late completion after isolation, a completion
inside the window with a newer request waiting, each creation step failing
(no leak, no retry), a submission failure, a completion count out of step, and
9P traffic answered on every poll while the output is wedged. It checks that
nothing can block, that the payload is the persistent frame, that the buffer is
never changed while the driver may read it (ASan with stack-use-after-return
detection catches a dangling payload), and the counters and log lines. It
cannot show what the real peripheral does.

Host tests: `embedded/tests/test_board.c` (the three layers with and without a
sensor, refusal vs failure vs retry, stuck output, invalid writes, fixed
widths, sanitised version text, permissions, offsets) and
`embedded/tests/test_ws2812.c` (pin policy for every pin 0..48, frames for the
six orders, cap as a ceiling for every value, spacing and its floor, failed
frames, a stepped-back clock, and the whole path through the board).

## 7. Security

* Plain 9P2000, no authentication, no encryption. Anyone who can reach the
  port can read and write. Trusted, isolated network only. The firmware logs a
  warning at boot. The adapter listens on all interfaces; the only interface is
  the Wi-Fi station. **Before powering the device on a network, whoever owns
  that network attests it is isolated** (no route to untrusted hosts, no
  client isolation exemptions); the firmware cannot check this.
* **The flashed image contains the credentials.** `WIFI_STORAGE_RAM` only
  stops the Wi-Fi driver from writing its own copy to NVS; the SSID and
  password are compiled into the image (`CONFIG_E9P_WIFI_*`), so they are in
  `sdkconfig`, `config/sdkconfig.{json,cmake,h}`, `main.c.obj`, `libmain.a`, the
  ELF and the `.bin`, and therefore in the flash of the device. Treat every
  build directory and every image built with credentials as secret material.
* Procedure (`tools/build.sh`, section 8): use a **disposable bench
  credential** (a dedicated SSID and password for the isolated network, not an
  account password); build with `umask 077` into a new directory of mode 700;
  never copy, archive, upload or attach a build directory, an image, a
  `configure.log`/`build.log` or a monitor capture to the repository, CI, an
  issue or a chat; keep the device physically controlled while it holds the
  image; **rotate the credential after the bench session** and delete the
  build directories (`rm -rf` of the one directory you created).
* `sdkconfig.local` is git-ignored together with `sdkconfig`, `build*/` and
  `builds/`. The SDK gives no proof that every log line is free of the SSID: the
  Wi-Fi driver logs the SSID at INFO on connect and `main.c` lowers the `wifi`
  tag to WARN; anything else the SDK prints is unreviewed, so serial captures
  are private until read.
* The firmware never prints the SSID or password. Open networks and passwords
  shorter than 8 bytes are refused. With no credentials the image starts
  neither Wi-Fi nor the server and logs that once.
* NVS is not erased automatically (destructive); if `nvs_flash_init` asks for
  it the firmware stops and logs why. Erasing needs 00i's approval.
* No host network setting is changed by anything here.

### Configuration control (M003-B)

Reproduced in the M003-A review: Kconfig defaults do not replace a value that
an existing `sdkconfig` already holds. Rebuilding in the same directory after
creating `sdkconfig.local` kept the empty credentials; the reverse, after
removing it, would silently keep the old ones. Two controls now stand:

1. `CMakeLists.txt` records a SHA-256 of the configuration inputs
   (`sdkconfig.defaults`, overlays, `sdkconfig.local`) in the build directory
   (`e9p_inputs.sha256`) and **fails** if the inputs differ from the record, or
   if an `sdkconfig` exists with no record. It never prints a value.
2. `tools/build.sh` always creates a new directory (mode 700) with a new
   `sdkconfig`, then compares the effective SSID and password in `sdkconfig`
   and in `config/sdkconfig.h` with the inputs (or with "empty" when there is
   no `sdkconfig.local`) inside the shell, printing only `OK` or `MISMATCH`. It
   rejects a credentials file with a repeated key, a backslash or an inner
   quote. It checks again after the build that `sdkconfig` did not change.

`tools/test_config.sh VERSION` runs add, change and removal with fictitious
credentials, the stale-directory failure, an overlay that would smuggle a value
in, and malformed files, and checks that nothing printed contains a value.

## 8. Build and test

Host (any shell, no SDK). Each compiler, sanitizer setting and flag set gets
its own build directory under `embedded/build/` (the tag is a checksum of
`CC`, `SAN` and `CFLAGS`), so objects are never reused across configurations:

```sh
make -C embedded SAN=1 test                 # gcc, ASan+UBSan
make -C embedded SAN=1 CC=clang-19 test
make -C embedded CFLAGS="-O2 -g -m32" test
embedded/tests/mutants/run.sh               # mutation check (config mutants need an SDK)
```

`test` runs `test_board`, `test_ws2812`, `test_net`, and `tests/test_smoke.sh`, which starts
`host_server` (the engine and the board provider over real loopback TCP) and the
POSIX synthetic server, and runs `tools/smoke9p.sh` against both. That is a
socket test of the same engine code the device runs; it is not lwIP and not a
Linux mount.

Firmware. One SDK per shell. `tools/build.sh` makes a private, new, verified
build and freezes it:

```sh
env -i HOME="$HOME" USER="$USER" PATH=/usr/local/bin:/usr/bin:/bin LANG=C.UTF-8 \
    bash --noprofile --norc
# inside it, ONE of:
. ~/.espressif/tools/activate_idf_v5.5.6.sh          # reference
. ~/.espressif/v6.0.2/esp-idf/export.sh              # compatibility
cd embedded/esp32
tools/build.sh 5.5.6                  # or 6.0.2; add --overlay sdkconfig.diag for B02
exit
```

It prints the new directory (`builds/<ver>-<utc>-<pid>-<n>`, mode 700), the
configuration check, and the frozen manifest's SHA-256. Extra checks:
`tools/test_tools.sh` (no SDK needed) and `tools/test_config.sh VERSION`
(SDK active).

The build runs no install step (network use during the build was not
monitored). Both SDKs build the same sources with no `#ifdef` on the SDK
version.

### Frozen images and manifest

`tools/freeze.sh` (called by `build.sh`) copies the three images to
`<build>/frozen/` (files mode 400, directory 500) and writes `manifest.txt`:
chip, SDK and toolchain and esptool versions, flash mode/frequency/size, reset
policy, baud, `stub=yes|no`, `credentials=present|absent`, the SHA-256 of the
configuration inputs, the Git commit and whether the tree was dirty, and for
each of bootloader (0x0), partition table (0x8000) and application (0x10000) its
size and SHA-256. It never holds a credential value. The SHA-256 of the manifest
is the **authorization token**: 00i authorizes one token, and `flash.sh`
requires it.

`tools/flash.sh` never builds and never calls `idf.py`. Given the manifest,
the token, the by-id port and the expected USB serial, it checks the token,
the exact key set, that the manifest lists **exactly the three pairs**
`0x0 bootloader.bin`, `0x8000 partition-table.bin` and `0x10000 app.bin`, each once
(offsets compared as text: `0X8000`, `0x08000`, a swapped address, a file at two
addresses, a pair listed twice, a missing or a fourth pair are all refused, and
the command always uses ascending addresses), every image's size and SHA-256, the esptool version, that
the port is a by-id symlink whose name contains the serial, that it resolves to
a character device and that no other process holds it, then prints the exact
commands. Default is a dry run that does not touch the port. `--execute` runs
`write_flash` and then `verify_flash` with the recorded settings. An erase is
never issued; an erase is a separate decision. Recompiling between the hash and
the flash (what `idf.py flash` can do) is therefore not possible on this path.
The hash of the application alone is not the manifest: the bootloader, the
partition table and the arguments are in it too.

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

## 9b. Continuous integration

`.github/workflows/ci.yml` runs, besides the core jobs, `embedded` (gcc and
clang, ASan+UBSan, `make -C embedded test` and `tools/test_tools.sh`),
`embedded32` (32-bit) and `embedded-mutants` (`tests/mutants/run.sh`; the
`config` mutants need an SDK and are skipped there, a survivor or a patch that no
longer applies still fails the job). **What CI does not cover:** the ESP-IDF
firmware build, `test_config.sh`, lwIP, the RMT peripheral and the device. A
green CI says the portable code and the host tools pass; it says nothing about
the image.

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

**Nothing below is passive.** Even the identification commands open the port,
toggle DTR/RTS into the ROM bootloader (`default_reset`), may load a stub
into RAM, and reset the chip afterwards (`hard_reset`), which can run the
image that is currently in flash. 00i must authorize the opening of the
port, the bootloader transition and the resets explicitly, for each step.

The onboard LED adds a physical check to gate 3: with 00i watching, one `echo 1 >
gpio/led` (through a mount or the loopback client) lights the LED at the cap
value, `echo 0` darkens it, `led_applied` follows the command and `led` stays
`?`. Colour order, the pin and the timing are confirmed by eye there, not by
the software.

Release gates, each separate and written by 00i: (1) identification only;
(2) flash of one named manifest token; (3) monitor and resets; (4) connection
to the isolated network; (5) Linux mount tests (privileged, M002 scripts).
Before gate 2, besides the blockers closed in M003-B: identification matches,
the pinout and the LED model are known (see the LED proposal), power and the
console path (USB-Serial-JTAG on GPIO19/20, UART0 on GPIO43/44 per the vendor)
are known, and 00i has said what in the existing flash may be overwritten.

```sh
# 0. stable name (listing it opens nothing); stop if it differs or is absent
S=68:EE:8F:DA:A8:58
PORT=/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_${S}-if00
ls -l "$PORT"; readlink -f "$PORT"
lsof "$(readlink -f "$PORT")" 2>/dev/null     # must print nothing

# 1. gate 1, in the clean 5.5.6 shell: read-only identification.
#    Prefer the ROM loader (no stub downloaded to RAM) where it works:
python -m esptool --chip esp32s3 -p "$PORT" --no-stub chip_id   # esptool 4.14
python -m esptool --chip esp32s3 -p "$PORT" --no-stub flash_id
#    Stop on any doubt. Require: ESP32-S3, MAC = $S, flash 4 MB.
#    Do NOT infer PSRAM or the pinout from these outputs.

# 2. gate 2: build (private, new directory), keep the printed token
tools/build.sh 5.5.6                      # prints the frozen manifest SHA-256
#    dry run first: shows the exact commands, touches nothing
tools/flash.sh --manifest builds/<dir>/frozen/manifest.txt --authorize <TOKEN> \
               --port "$PORT" --expect-serial "$S"
#    the real run, only with 00i's written release for this TOKEN:
tools/flash.sh --manifest builds/<dir>/frozen/manifest.txt --authorize <TOKEN> \
               --port "$PORT" --expect-serial "$S" --execute

# 3. gate 3, monitor (read-only capture; the capture is private)
idf.py -B builds/<dir> -p "$PORT" monitor        # Ctrl-] to leave
#    expect "embedded-9p m003c-0, v5.5.6", the plain-9P warning, then either the
#    "no Wi-Fi credentials" line or "got IPv4 ..." and "listening on tcp/5640".
```

Then, unprivileged and from the host on the isolated network:
`tools/smoke9p.sh <device-ip> 5640 --profile board`. Repeat with the 6.0.2
build only after the 5.5.6 run is understood.

Recovery if the board does not boot: hold BOOT while plugging USB and flash the
same frozen manifest again. An `erase_flash` is a separate decision of 00i.

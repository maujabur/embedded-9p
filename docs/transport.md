# Transport contract and connection policy

For the agents building the transports (POSIX TCP harness in issue #2, then
lwIP in #3). The core never touches sockets; this document says what the
transport must do and which connection policies are open.

Status: the contract (section 1) is implemented by the core and by the POSIX
transport (`src/posix/e9p_tcp.c`) and tested over real sockets and with the
Linux client. Of the admission policies (section 3), `REJECT_NEW` + `grace`,
keepalive and the policy hook are implemented; the others are not. Measured
results: [linux-mount.md](linux-mount.md).

Implemented in the POSIX transport: one thread and one `poll()` loop;
`max_conns` (1 to 16) sessions, each with its own rx/tx buffers of `msize_max`;
a bounded wait queue (`max_waiting`, `grace_ms`); a hook
(`e9p_admit_fn`) that can return HOLD, REJECT or EVICT a given active
connection; `TCP_KEEPIDLE/INTVL/CNT` on accepted sockets; optional `TCP_USER_TIMEOUT` (`user_timeout_ms`); a frame timeout
(first byte to complete frame, default 5 s); a setup window (admission to
first successful Tattach, default 10 s, section 4); a send timeout (reply not
draining, default 10 s); no timeout between frames of an established
connection. A reply the socket cannot take is queued and the connection is not
read again until it drains. Work per loop iteration is bounded (section 6).

## 1. Contract with `e9p_session_handle()`

```
accept connection
  e9p_session_reset(s)                     /* clean slate; idempotent       */
  loop:
    read 4 bytes                           /* partial reads are normal      */
    bound = e9p_session_msize(s) ? e9p_session_msize(s) : msize_max
    e9p_frame_size(rx, 4, bound, &size)    /* E9P_ERR_SIZE: close           */
    read size-4 more bytes into rx+4
    r = e9p_session_handle(s, rx, size, tx, tx_cap, &tx_len)
    if r == E9P_DROP:       close
    if r == E9P_DONE:       send tx[0..tx_len) completely, handling partial
                            sends; a send error closes the connection
    if r == E9P_PENDING:    (not produced yet) send nothing
  on any close or error:
    e9p_session_reset(s)                   /* releases provider resources   */
```

Rules:

- `rx` and `tx` are each at least `msize_max` bytes; `tx_cap >= msize_max`
  or the core returns `E9P_DROP`.
- `rx_len` must be exactly one frame. Do not pass partial or multiple frames.
- Never assume one `recv()` returns one frame (lwIP does not).
- The reply is built in `tx`, which may contain a pointer-free copy of data
  read straight from the provider. `tx` is free again once the send is done.
- All calls for a session happen on one thread. Different connections
  (sessions) may run on different threads if the provider is thread-safe.
- A partial frame must time out (suggested: a few seconds after the first
  byte). Idle time between frames of an ESTABLISHED connection must NOT time
  out by default; a mount may be quiet for hours. A connection that has not
  yet attached is different: it needs its own absolute deadline (section 4),
  or one silent peer can hold a scarce slot forever (audit B03).
- A deadline is checked BEFORE dispatching a frame, with a fresh clock, not
  only by a periodic sweep (section 6).

## 2. What the Linux client does when things break

Read from `net/9p/trans_fd.c` and `client.c` (master, 2026-12-13):

- The kernel TCP transport does not enable TCP keepalive: the string
  `KEEPALIVE` does not occur in `trans_fd.c`. If the device disappears, the
  client learns it only when its own transmissions time out at the TCP
  level. **Measured (#2, netns):** with the network lost for good and a
  request in flight, the request failed after 959.7 s (`tcp_retries2=15`).
- A request in flight on a dead connection stays blocked until the
  transport reports an error. On error the client marks the connection
  `Disconnected` and fails outstanding requests (`trans_fd.c` sets
  `client->status = Disconnected`). The mount is then stale; recovery is
  unmount (`umount -f` or `-l`) and mount again. I found no code path that
  reconnects inside the same mount. **Measured (#2):** after the server was
  killed, requests failed with `EIO` within 15 ms and a plain `umount` took
  50 to 74 ms; a remount against a new server worked.
- **Measured (#2):** the client has no timeout for a server that stays
  connected but silent. A frozen server left `cat` in uninterruptible sleep
  until the server answered or the connection closed. With keepalive on, the
  frozen server's kernel kept answering the probes: nothing closed in 60 s
  (measured, netns S5).
- Therefore the device will see a *new TCP connection and a new Tversion*
  after every recovery, never a resumed session.

### Why keepalive alone is not enough (measured on Linux, linux-mount.md section 9)

Keepalive probes only start on an *idle* connection. Measured with injected
loss (Linux on both ends): an idle connection was closed by keepalive in 10 s
(5,2,3) and 45 s (30,5,3), as calculated. When the server's last reply was
never acknowledged, the kernel retransmitted instead and closed the connection
only after 973.6 s (`tcp_retries2=15`); keepalive had no effect.
`TCP_USER_TIMEOUT` brought that to 15.4 s (15000 ms) and 5.5 s (5000 ms), but
did not shorten the client's wait, and it would turn an outage that heals by
itself (a 60 s outage healed transparently without it) into a dead mount. The
same Linux client waited 959.7 s before failing a request when the network
was lost for good. lwIP has no `TCP_USER_TIMEOUT`, and none of these timings
transfer to lwIP.

Also: keepalive and `TCP_USER_TIMEOUT` are handled by the kernel's TCP, so
they cannot detect a server *process* that is frozen while its socket stays
up. The Linux client has no timeout either (measured, SIGSTOP), so a hung
server blocks its users until it answers or the connection is closed. On the
device that has to be prevented in the server (bounded provider callbacks, a
watchdog), not detected from outside.

## 3. Stale connections and admission policy (proposal)

Problem: the device may still hold an abandoned connection (host rebooted,
cable pulled, Wi-Fi roamed) when a legitimate client reconnects. With
`max_connections == 1` the new client is refused until the old one dies. The
opposite policy ("newest wins") would let any host on the network cut off a
working session by connecting, which is why it is **not** the default.

### Detecting an abandoned connection

| Mechanism | Detects | Cost | Notes |
|---|---|---|---|
| TCP keepalive | silent peer loss | tiny | ESP-IDF lwIP supports `SO_KEEPALIVE`, `TCP_KEEPIDLE`, `TCP_KEEPINTVL`, `TCP_KEEPCNT` per socket ([ESP-IDF lwIP guide](https://docs.espressif.com/projects/esp-idf/en/latest/api-guides/lwip.html)); whether a Kconfig option must also be enabled is **[unverified]** |
| Peer RST/FIN | clean close | none | handled by `recv()` returning 0 or an error |
| Application ping | none | n/a | impossible in 9P: a server cannot send unsolicited messages |

Keepalive is therefore the only liveness probe. Example timing, not
measured: idle 30 s, interval 5 s, count 3, so a vanished peer is declared
dead after about 45 s of silence.

### Policies (configurable in the transport, not in the core)

| Policy | Behavior | Risk |
|---|---|---|
| `REJECT_NEW` (proposed default) | Keep the existing session; refuse or ignore new connections while the table is full | Locked out until keepalive reaps the dead peer |
| `REJECT_NEW` + `grace` | As above, but a waiting new connection is held for `grace` seconds so keepalive can free the slot first | A hung client is possible only for `grace` seconds |
| `REPLACE_IF_IDLE` | Evict the old session only if it has had no traffic for `idle` seconds *and* the new peer is on an allow-list (same source address, or configured) | Needs an allow-list |
| `REPLACE_OLDEST` | Newest wins | Any host can evict the current client; acceptable only on an isolated bench network |
| `MULTI(n)` | Up to n sessions, each with its own session memory | n times the RAM (docs/memory.md) |

Recommendation for the first harness (#2): implement `REJECT_NEW` + `grace`
and keepalive, and provide a policy hook so the others can be added without
touching the core. Choose the policy per deployment; record the choice in the
firmware configuration, not in the protocol core.

### Interaction with the core

The core is unaware of connections. Whatever the policy, the transport must
call `e9p_session_reset()` when it closes or evicts a connection; this is
what returns provider resources (the `clunk` callback runs for every fid
that was open). A session is not shared between connections.

## 4. Connection lifecycle and the setup window (B03)

```
 admitted ──Tversion ok──▶ NEGOTIATED ──Tattach ok──▶ ESTABLISHED
    NEW  ◀───────────── Tversion (any state: core resets the session)
```

| Phase | How the transport knows | Deadline that applies |
|---|---|---|
| NEW | admitted; core has no negotiated msize | setup window |
| NEGOTIATED | `e9p_session_msize() != 0`, never attached | setup window |
| ESTABLISHED | a Tattach succeeded (latched; stays even if every fid is later clunked) | none between frames |
| partial frame (any phase) | first byte of a frame seen, frame incomplete | `frame_timeout_ms` |
| reply queued (any phase) | send buffer not drained | `send_timeout_ms` |

`setup_timeout_ms` (default 10000, 0 = off) is **absolute**: it starts at
admission (the moment a slot is granted, not when the TCP connection was
queued) and is never moved by received bytes, partial frames, valid frames or
repeated Tversion. The only things that end it are a successful Tattach
(ESTABLISHED) or the close of the connection. Consequences:

- silent peer, version-only peer, a peer that repeats Tversion, and a peer that
  trickles valid frames inside `frame_timeout_ms` are all closed at the same
  instant (setup deadline, plus the tolerance in section 6);
- a Tattach that completes after the deadline is not answered: the connection
  is closed before dispatch;
- renegotiation: a Tversion on an ESTABLISHED connection resets the session
  (core semantics: all fids clunked) and returns the connection to NEW with a
  fresh window starting at that Tversion. It is counted
  (`stats.renegotiations`). Further Tversions before the next Tattach do not
  restart it. The Linux client does not renegotiate on a live mount;
- a slot freed by the deadline is available to a waiting connection at once
  (admission runs in the same loop iteration). The newcomer's window starts at
  its actual promotion: the clock is read inside `conn_start`, after any
  provider `clunk`, admission-hook eviction or log write that freed the slot,
  never taken from a value sampled before them (M002-R finding R3). Queue
  time is a separate budget (`grace_ms`) and is never charged to the setup
  window;
- admission priority, per waiter in queue order, with a fresh clock each time:
  (1) a free slot promotes the waiter even if its grace period ran out in the
  same instant; (2) otherwise the admission hook decides (REJECT, EVICT, HOLD);
  (3) otherwise an expired grace refuses it. Each loop iteration runs the
  deadline sweep first, then admission, so a slot freed by a deadline in that
  sweep reaches a waiter whose grace has also expired. A slot freed LATER in
  the iteration (a peer's EOF) is seen by the next admission pass, and a
  waiter whose grace expired before that pass is refused;
- a malformed Tversion (it does not unpack, so the core answers Rerror
  without resetting) does not count as a renegotiation and changes nothing; a
  well-formed Tversion the core refuses (msize too small) does reset and does
  count. The transport decides this by unpacking the frame, not by the raw type
  byte;
- `0` leaves a silent peer able to hold a slot indefinitely. Use only on a
  trusted, isolated bench.

Default rationale: 10 s is twice `frame_timeout_ms` and covers the two round
trips (Tversion, Tattach) a Linux `mount` needs. It is a **configuration
choice (unmeasured on Wi-Fi or ESP32)**: no mount handshake timing was
measured for this value. Revisit with real device timing.

Observability: `stats.setup_timeouts` (also counted in `timeouts`),
`stats.renegotiations`; the admission hook receives `phase` and
`setup_left_ms` for each active connection (e.g. to evict a never-established
peer first); log lines `establish`, `renegotiation`, and the close reason
`setup deadline expired`.

## 5. Socket options (C04)

Each accepted socket gets these options. The classification says what a
failure means. A failed option is never ignored: it is counted, logged with
errno, and the effective values are read back with `getsockopt` and available
through `e9p_tcp_sockopts_last()` and the `sockopts ...` log line.

| Option | Class | Applied when | If it fails (default policy) |
|---|---|---|---|
| `SO_KEEPALIVE`, `TCP_KEEPIDLE` | REQUIRED | `keepalive_idle_s != 0` | connection refused (counted in `sockopt_required_failed`, `sockopt_refused`, `rejected`) |
| `TCP_KEEPINTVL`, `TCP_KEEPCNT` | REQUIRED | when > 0 | same |
| `TCP_USER_TIMEOUT` | REQUIRED | `user_timeout_ms != 0` | same |
| `TCP_NODELAY` | OPTIONAL | always | served; `sockopt_optional_failed`; only latency changes |
| `SO_SNDBUF`, `SO_RCVBUF` | OPTIONAL | `sndbuf`/`rcvbuf` > 0 (test aid) | served; counted |

`allow_degraded_sockopts = 1` serves the connection anyway when a REQUIRED
option fails: it is counted in `sockopt_degraded`, a `DEGRADED` line is logged
and the report shows what is really in force (for example the kernel default
keepalive idle instead of 30 s). Degraded means the abandoned-peer detection
described in section 3 is **weaker than configured**; the application decides
whether that is acceptable. Not configuring keepalive or a user timeout makes
those options non-required.

Linux read-back reports `SO_SNDBUF`/`SO_RCVBUF` doubled. Config values
above `INT_MAX` for the keepalive fields are rejected by `e9p_tcp_create`
(`EINVAL`).

**lwIP:** this document makes no claim about which of these options exist or
behave the same on lwIP. They are unverified for the ESP-IDF version in use
and must be checked on the target; a port should keep the same classification
and report API so a missing option is visible instead of silent.

## 6. Deadlines and fairness (C02, C03)

**Frame and setup deadlines are enforced before dispatch.** Each loop
iteration first closes every connection whose deadline has passed (before
reading any input), and `conn_serve` re-checks with a fresh clock at the top
of each frame and again immediately before `e9p_session_handle()`. A frame
whose deadline passed while the loop was busy or sleeping is discarded with no
callback and no reply. The clock is `CLOCK_MONOTONIC`.

Tolerance, stated exactly:

- A connection is judged late when the transport *observes* it: at the next
  loop iteration, so detection is within `TICK_MS` (100 ms, the longest
  `poll()` sleep while any timer is armed) plus whatever time the loop spent
  elsewhere (other connections, provider callbacks). Provider callbacks are
  synchronous and are not preempted: a slow callback delays every deadline.
- The frame clock starts when the transport first *sees* a byte of the frame,
  not when the kernel received it. If the first and the last bytes of a frame
  are first seen in the same `recv()`, the frame cannot be judged late even if
  it sat in the kernel queue. Bound this by keeping iterations short.
- The deadline is not a hard real-time guarantee for hardware commands: a
  command accepted just before its deadline is still executed at full speed.
  Accepted is not confirmed physical execution.

**Send deadline.** Before a `POLLOUT` write the connection is judged ONCE with a
fresh clock against every applicable deadline (setup window, frame, send): if
any has expired nothing is written, and the chosen reason (setup first, then
frame, then send) is counted once. `send_timeout_ms` itself is judged
immediately before that write, so a `poll()` that slept past the deadline cannot be
rescued by late progress, and progress is dated when bytes are actually sent
(and a queued reply when it was queued, after the provider callback), so a slow
callback does not use up the send budget. The boundary is `>=`: a reply still
pending exactly `send_timeout_ms` after its last progress is cut.

**Accept errors.** `accept()` failures other than `EAGAIN`/`EINTR` (`EMFILE`,
`ENFILE`, `ENOBUFS`...) leave the pending connection in the queue, so the
listener stays readable. The transport counts them (`stats.accept_errors`) and
stops polling only the listener for 100 ms; established sessions, deadlines and
timers continue. Disconnected waiters are probed and dropped on every
iteration, also while the listener is busy.

**Accept budget.** At most `E9P_TCP_ACCEPTS_PER_TURN` (4) `accept()` calls per
`e9p_tcp_run_once()`, then established connections are served (up to 16
frames each) and deadlines run. The remainder waits in the listen queue
(`listen` backlog 8; the loop returns to it at once because the socket is
still readable). Rounds cut by the budget are counted in
`stats.accept_budget_hits`. Measured on loopback (host, ASan build): see the
M002 report; the test asserts the bound and that an established session is
answered within one iteration during a flood.

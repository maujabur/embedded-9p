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
(first byte to complete frame, default 5 s); a send timeout (reply not
draining, default 10 s); no timeout between frames. A reply the socket cannot
take is queued and the connection is not read again until it drains.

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
  byte). Idle time between frames must NOT time out by default; a mount may
  be quiet for hours.

## 2. What the Linux client does when things break

Read from `net/9p/trans_fd.c` and `client.c` (master, 2026-12-13):

- The kernel TCP transport does not enable TCP keepalive: the string
  `KEEPALIVE` does not occur in `trans_fd.c`. If the device disappears, the
  client learns it only when its own transmissions time out at the TCP
  level. **[unmeasured]**: no packet loss was injected in #2 (needs a network
  namespace and `tc netem`, see linux-mount.md proposal P3).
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
  until the server answered or the connection closed.
- Therefore the device will see a *new TCP connection and a new Tversion*
  after every recovery, never a resumed session.

### Why keepalive alone is not enough (analysis, **not yet measured**)

Keepalive probes only start on an *idle* connection. If the server has sent
data that the peer never acknowledges (the reply of the last request, with
the network lost right after it), the kernel retransmits instead, and
`tcp_retries2` (default 15, the kernel documentation gives about 15 minutes)
bounds that, not the keepalive settings. `TCP_USER_TIMEOUT` closes that gap on
Linux; lwIP has no such option. `tests/netns_silent_loss.sh` is written to
measure both cases with injected packet loss, and has **not been run**: it
needs the owner's approval for `ip netns` and `tc`.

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

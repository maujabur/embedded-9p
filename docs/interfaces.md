# Public interfaces

Other agents build on these. Status: **implemented** (code and tests exist)
or **designed** (documented, not coded). Changes are listed in the change
log at the bottom.

```
transport (bytes)  ->  e9p_session_handle()  ->  provider callbacks
                       include/e9p/e9p.h          (your resources)
                       include/e9p/e9p_codec.h
```

## 1. Codec: `include/e9p/e9p_codec.h` (implemented)

Stateless, allocation-free, zero-copy. See the header for the full contract.

| Function | Purpose |
|---|---|
| `e9p_frame_size(buf, avail, max_frame, &size)` | After the first 4 bytes, learn the frame size or reject it. |
| `e9p_unpack(buf, len, max_frame, &msg)` | Decode exactly one frame. Strings and data point into `buf`. |
| `e9p_pack(buf, cap, &msg, &len)` | Encode one message; `E9P_ERR_NOSPACE` if it does not fit. |
| `e9p_stat_size/pack/unpack` | One stat structure (directory data). |
| `e9p_status_name(s)` | Diagnostics. |

Strict decoding: `size == len`, all fields fit, no NUL in strings,
`nwname`/`nwqid <= 16`, `count` equals the remaining bytes, stat sizes
consistent, no trailing bytes. Hence `pack(unpack(x)) == x` for every
accepted frame (fuzz-checked). Name and fid semantics are not the codec's
business.

## 2. Session core: `include/e9p/e9p.h` (implemented)

```c
e9p_status e9p_session_init(e9p_session *s, e9p_fid *fids, size_t fid_cap,
                            const e9p_config *cfg, const e9p_provider *prov,
                            void *ctx);
e9p_result e9p_session_handle(e9p_session *s, const uint8_t *rx, size_t rx_len,
                              uint8_t *tx, size_t tx_cap, size_t *tx_len);
void       e9p_session_reset(e9p_session *s);
uint32_t   e9p_session_msize(const e9p_session *s);
uint16_t   e9p_session_fids_in_use(const e9p_session *s);
uint16_t   e9p_session_fids_peak(const e9p_session *s);
```

`e9p_result`: `E9P_DONE` (reply in `tx`), `E9P_PENDING` (reserved, never
returned yet), `E9P_DROP` (close the connection). Message behavior is in
[semantics.md](semantics.md); what the transport must do is in
[transport.md](transport.md).

### Configuration

| Field | Meaning | Constraint |
|---|---|---|
| `msize_max` | largest frame; rx and tx buffers must each be this big | `>= 256` (`E9P_MSIZE_MIN`). Linux needs `>= 4096` |
| `max_fids` | FID table size | `>= 1`; **recommended 64**, reduced profile 32 (see docs/memory.md, docs/linux-mount.md) |
| `max_pending` | reserved for deferred replies | must be 0 |

### Memory ownership and alignment

- **Session memory.** The caller provides two correctly typed objects: one
  `e9p_session` and an array `e9p_fid fids[fid_cap]` with `fid_cap >=
  max_fids`. Declare them (`static e9p_session sess; static e9p_fid
  fids[32];`) or allocate them with `calloc`/`malloc` as those types. Do not
  place them inside a `uint8_t` or `uint64_t` buffer: C's effective-type rules
  make that undefined behaviour, which is why the earlier `void *mem` design
  was replaced (audit finding B01). Alignment is therefore the compiler's
  or allocator's job; `e9p_session_init` still rejects a pointer that is
  misaligned for its type (`E9P_ERR_ALIGN`, a caller bug) and `fid_cap <
  max_fids` (`E9P_ERR_NOSPACE`). The core zeroes `*s` and the first
  `max_fids` entries, uses them until the session is discarded, and never
  frees them. Footprint is `sizeof(e9p_session) + max_fids * sizeof(e9p_fid)`
  (28 + 16 x n on 32-bit targets), unchanged from before. The headers compile
  as C99 and C++ (`-fsyntax-only` checked with g++ and clang++).
- **rx/tx buffers.** Owned by the caller, passed on every call. The core
  keeps no pointer into them after `e9p_session_handle()` returns. During the
  call, decoded strings and data are views into `rx`; provider `write`
  receives a pointer into `rx`, and provider `read` receives a pointer into
  `tx`. Both are valid only for the duration of that callback.
- **Provider tables.** `e9p_provider`, the `e9p_node` array, the node name
  strings and the `owner` string must outlive the session. They are read-only
  and may live in flash.
- **Alignment of buffers.** `rx` and `tx` need no alignment: the codec reads
  and writes bytes. (Providers may want aligned buffers for DMA; the core
  does not require them.)

### Concurrency

- A session is single-threaded. All calls on one session and all its
  provider callbacks occur on the thread calling `e9p_session_handle()` or
  `e9p_session_reset()`.
- Provider callbacks must not block, must not call back into the session,
  and must return quickly. Anything slow belongs to the deferred-reply
  design below.
- Several sessions may exist (multi-connection). They share the provider and
  `ctx`; if sessions run on different threads the provider must lock its own
  state.

### Provider callbacks (implemented)

```c
typedef struct e9p_provider {
    const e9p_node *nodes; uint16_t n_nodes;
    const char *owner;                       /* NULL -> "e9p" */
    int32_t (*read)(void *ctx, const e9p_node *n, uint64_t off,
                    uint8_t *buf, uint32_t count);
    int32_t (*write)(void *ctx, const e9p_node *n, uint64_t off,
                     const uint8_t *buf, uint32_t count);
    int32_t (*open)(void *ctx, const e9p_node *n, uint8_t mode);
    void    (*clunk)(void *ctx, const e9p_node *n);
    int32_t (*truncate)(void *ctx, const e9p_node *n, uint64_t length); /* optional */
    uint64_t (*length)(void *ctx, const e9p_node *n);                   /* optional */
} e9p_provider;
```

- Return `>= 0` (bytes) for success or `-E9P_E_xxx` for failure. The core
  maps each code to the Rerror text the Linux client understands
  (`e9p_err_text`). Unknown codes become `i/o error`.
- `read` fills `buf` directly in the transmit buffer: no copy. Return 0 at
  or beyond the end of content. Returning more than `count` is reported as
  an i/o error.
- `clunk` is called exactly once for each successful open, including when a
  session reset discards the fid and when the core rolls back an open because
  `truncate` failed. A missing `open` callback means acquisition always
  succeeds: the fid opens without a call and `clunk` is still called for it,
  exactly once.
- `truncate` (optional) is the single truncation hook for finite content. It
  runs for a length-only `Twstat` (how Linux sends `open(O_TRUNC)` and
  `truncate(2)`) and for `Topen` with OTRUNC (length 0). The core has checked
  that the node is a file with the other-write bit. NULL on finite content:
  truncation is refused (`Operation not permitted`), never silently accepted.
  Nodes flagged `E9P_NF_CMD` (see below) never reach it. **Provider
  obligation:** when `truncate` returns an error it must have left content
  and length unchanged (validate first, then mutate). The core cannot roll
  bytes back. It makes exactly one attempt and does not retry.
- `open` receives the Topen mode with OTRUNC and ORCLOSE cleared. For
  Topen|OTRUNC the order is: permission/kind checks, `open`, then `truncate(0)`.
  If `truncate` fails the core calls `clunk` (undoing the open, even when
  `open` is NULL) and returns the error, leaving the fid unopened. Open plus
  truncate is **not atomic across concurrent sessions**: another session can
  observe the opened-but-not-yet-truncated state, and the truncation is
  visible before the Ropen reply (the core is synchronous; this matters only
  if providers share state between sessions on different threads).
- `e9p_node.flags` (appended; 0 = finite content). `E9P_NF_CMD` marks a
  command/state resource with no stored content (`led`, `sink`): truncation to
  length 0 is an explicit successful no-op without calling `truncate`; other
  lengths give `wstat prohibited`. `e9p_session_init` rejects unknown flag bits
  and CMD on directories (`E9P_ERR_TREE`).
- `length` (optional, appended after `truncate`; NULL keeps the earlier
  behaviour of reporting 0) supplies the length shown by `Tstat` and by
  directory entries for file nodes. Directories always report 0. It must be
  cheap, must not fail and must not block. What the number has to mean for
  each kind of resource is in semantics.md, "Resource kinds and length".
- Directories are never passed to `read` or `write`.

### Nodes, identity and qid (implemented)

```c
typedef struct e9p_node {
    const char *name; uint32_t mode; uint16_t parent; uint32_t app_id;
} e9p_node;
```

A node is identified by its index in the table. **Decision:** the core owns
the wire identity: `qid.path = index + 1`, `qid.version = 0`. `app_id` is the
application's own handle and never appears on the wire. Reasons: qid.path must
be unique and stable per mount, which the index guarantees by construction;
application ids may repeat (several nodes backed by one resource); and the
application cannot create a duplicate-qid bug. The cost is that reordering
the table across firmware versions changes qids, which only matters across
remounts. Table rules are checked by `e9p_session_init` (`E9P_ERR_TREE`):
root first and a directory, parent index below child index, parent is a
directory, valid unique sibling names, mode bits limited to `DMDIR | 0777`.
Dynamic trees are out of scope for this phase.

## 2b. POSIX TCP transport: `include/e9p/e9p_tcp.h` (implemented)

Not part of the portable core. One thread, one `poll()` loop, storage
allocated once in `e9p_tcp_create`.

| Function | Purpose |
|---|---|
| `e9p_tcp_config_default(&cfg)` | safe defaults (127.0.0.1:5640, msize 8192, 64 fids, 1 connection) |
| `e9p_tcp_create(&cfg, &err)` | listen socket + per-connection sessions and buffers |
| `e9p_tcp_run_once(srv, ms)` / `e9p_tcp_run(srv)` | serve; `e9p_tcp_stop` is async-signal-safe |
| `e9p_tcp_stats_get(srv, &st)` | counters: accepted, rejected, evicted, frames, drops, timeouts (all deadlines), setup timeouts, renegotiations, accept budget hits, socket option failures/refusals/degradations, partial sends, peak fids |
| `e9p_tcp_sockopts_last(srv, &r)` | effective socket options of the most recently accepted connection (docs/transport.md section 5) |
| `e9p_tcp_destroy(srv)` | resets every session (provider `clunk` runs) and closes sockets |

Limits: `max_conns` 1 to 16, `max_waiting` 0 to 8, `msize_max`, `max_fids`.
Admission hook: `e9p_admit_fn` (see transport.md section 3).

Changed in M002 (recompile every consumer; no positional initializers of these
structs): `e9p_tcp_config` gained `setup_timeout_ms` and
`allow_degraded_sockopts`; `e9p_tcp_conn_info` gained `phase` and
`setup_left_ms`; `e9p_tcp_stats` gained the counters listed above;
`e9p_tcp_sockopts_last` and `E9P_TCP_ACCEPTS_PER_TURN` are new. Behavior: new
connections now have a 10 s setup window by default (set 0 for the old
behavior); a required socket option that fails now refuses the connection
instead of being ignored.

## 3. Deferred replies (designed, not implemented)

Blocking reads (issue #4, `/events`) need a request to outlive
`e9p_session_handle()`. The API already reserves `E9P_PENDING` and
`max_pending`. Lifecycle, so that today's interfaces do not change:

1. A provider `read` returns the reserved code `-E9P_E_PENDING` (to be
   added) to say "no data yet". The core records `{tag, fid, offset, count}`
   in a pending table of `max_pending` entries; if the table is full it
   replies Rerror `Resource temporarily unavailable`. The handler returns
   `E9P_PENDING` and sends nothing.
2. Later, on the session's thread, the transport calls
   `e9p_session_complete(s, tag, ...)` with data or an error. The core
   builds the Rread/Rerror into `tx` and removes the pending entry. A
   completion for a tag no longer pending is ignored.
3. **Tflush(oldtag):** if `oldtag` is pending, the core calls the
   provider's `cancel(ctx, node, tag)`, removes the entry and replies
   Rflush; the cancelled request never gets a reply. If `oldtag` already
   completed, Rflush is simply sent after that reply. Order on the wire:
   a reply to `oldtag` is never sent after Rflush.
4. **Tag uniqueness:** a new request whose tag is still pending gets Rerror
   `protocol botch`.
5. **Clunk or remove of a fid with a pending request** cancels the request
   first. **Tversion and `e9p_session_reset`** cancel all pending requests
   silently.
6. Provider code never calls the core. It signals readiness to the transport
   (a queue or event of the transport's choosing), and the transport calls
   `e9p_session_complete` on the owning thread. This keeps the
   single-threaded rule intact.

## 4. Dialect evolution (policy)

The core speaks only plain 9P2000. To keep 9P2000.u or .L possible without
rewriting callers:

- Dialect decisions are confined to `version_ok()` in `e9p_core.c` and the
  codec's per-message pack/unpack switches; handlers use `e9p_msg`, not
  bytes.
- A later dialect would add a `dialect` argument through *new* functions
  (for example `e9p_unpack_d`), leaving the current signatures alone, and
  extend `e9p_stat` and `e9p_msg` with fields at the end of the structures.
- No current API promises that 9P2000 is the only dialect; none exposes wire
  layout beyond `e9p_msg`.

## Text and UTF-8

All 9P strings are text and are validated as strict UTF-8 (RFC 3629) by the
codec, on decode (malformed -> `E9P_ERR_STRING`; the session answers `protocol
botch`) and on pack (a provider cannot emit a malformed name). Rejected:
truncated sequences, stray continuation bytes, overlongs (`C0`, `C1`,
`E0 80..9F`, `F0 80..8F`), surrogates (`ED A0..BF`), codepoints above
U+10FFFF, bytes `F5..FF`. Accepted: all other well-formed sequences,
including noncharacters. NUL inside a string is still rejected, as before.
`e9p_session_init` applies the same check to node names and `owner`
(`E9P_ERR_TREE` / `E9P_ERR_ARG`). Binary payloads (Tread/Twrite/Rread data)
are never validated. `e9p_utf8_valid` is public in `e9p_codec.h`.

## Change log
- 2026-12 (M001, **API break**): `e9p_session_init` now takes a typed
  `e9p_session *` and `e9p_fid *` array (audit B01):
  `init(s, fids, fid_cap, cfg, prov, ctx)` instead of `init(mem, mem_len, cfg,
  prov, ctx, &out)`. `E9P_SESSION_MEM`, `E9P_SESSION_STORAGE` and
  `E9P_MEM_ALIGN` removed. `e9p_node` gained a trailing `flags` field (+4
  bytes per node on 32-bit; positional initialisers with fewer fields trigger
  `-Wmissing-field-initializers` under `-Wextra`, add `, 0` or use designated
  initialisers). Truncation policy unified (C07, `E9P_NF_CMD`); `open` no
  longer sees OTRUNC. Strict UTF-8 on all strings (C08). `e9p_err_text`
  tolerates `INT_MIN` (C09). Directory read cursor committed only on success
  (C05). Added `e9p_utf8_valid`.
- 2026-12-13 (P1): `e9p_provider.length` appended (optional). `Tstat` and
  directory entries report it. No existing signature changed.
- 2026-12-13 (P2): recommended `max_fids` is 64 (32 = reduced profile). The
  POSIX transport default changed from 32 to 64.
- 2026-12-13 (P3): `e9p_tcp_config.user_timeout_ms` (`TCP_USER_TIMEOUT`) added;
  server log lines carry an epoch-millisecond prefix.
- 2026-12-13 (issue #2): `e9p_provider.truncate` appended (optional); core accepts
  a length-only `Twstat` (Linux `open(O_TRUNC)`). POSIX transport added in
  `e9p_tcp.h`. No existing signature changed.

- 2026-12-13: codec header introduced (issue #1, step 1).
- 2026-12-13: `e9p.h` introduced: session, provider, errors, memory macros.
  `e9p_status` gained `E9P_ERR_ALIGN` and `E9P_ERR_TREE`. Proposal changes
  from the first draft: errors are numeric codes; node field `id` became
  `app_id` and is separate from `qid.path`; `e9p_session_handle` takes
  explicit `rx_len` and `tx_cap`; `max_fids` defaults to 32.

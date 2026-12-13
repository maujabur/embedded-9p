# Public interfaces

Other agents build on these. Status per interface: **implemented** (code and
tests exist), **proposed** (design only; do not code against it yet).
Changes are listed in the change log at the bottom.

## 1. Codec: `include/e9p/e9p_codec.h` (implemented)

Layering: `transport` (bytes) -> **codec** (frames <-> `e9p_msg`) -> state
machine -> provider. The codec has no state, no allocation and no I/O.

| Function | Purpose |
|---|---|
| `e9p_frame_size(buf, avail, max_frame, &size)` | Transport helper: after receiving the first 4 bytes, learn the total frame size, or reject it. |
| `e9p_unpack(buf, len, max_frame, &msg)` | Decode exactly one complete frame. Zero-copy: strings and data point into `buf`. |
| `e9p_pack(buf, cap, &msg, &len)` | Encode one message. Fails with `E9P_ERR_NOSPACE` if it does not fit. |
| `e9p_stat_size`, `e9p_stat_pack`, `e9p_stat_unpack` | One stat structure, for directory data and for tests. |
| `e9p_status_name(s)` | Diagnostics. |

### Contract

- **Strict decoding.** A frame is accepted only if `size == len`, all fields
  fit, strings contain no NUL, `nwname`/`nwqid <= 16`, Rread/Twrite `count`
  equals the remaining bytes exactly, stat sizes are internally consistent,
  and nothing is left over. Hence `pack(unpack(x)) == x` for every accepted
  frame (checked by fuzzing).
- **Lifetime.** `e9p_msg` strings and data are views into the input buffer.
  The state machine must finish with them (or copy) before reusing the rx
  buffer.
- **Not checked by the codec** (the state machine's job): fid and tag
  validity, msize negotiation, `/`, `.`, `..` in names, permissions, UTF-8
  validity, `offset`/`count` against file size, Tversion string meaning.
- **Bounds.** Frames are limited by `max_frame` (the negotiated msize) and
  by `E9P_MAX_FRAME` (16 MiB - 1), so all 32-bit arithmetic is overflow-free.
  Before Tversion completes, the transport should pass a conservative bound
  (`E9P_MIN_MSIZE_LINUX` or the configured maximum msize).
- **Threading.** Re-entrant; no globals.
- **Dialect.** Plain 9P2000 only.

### Transport usage sketch

```c
uint8_t rx[MSIZE];
/* 1. read 4 bytes into rx */
e9p_frame_size(rx, 4, MSIZE, &size);       /* E9P_ERR_SIZE: drop connection */
/* 2. read the remaining size-4 bytes into rx+4 */
e9p_unpack(rx, size, MSIZE, &msg);         /* error: see below */
```

On a codec error the state machine replies `Rerror` using the tag if the
header was readable, or closes the connection if the frame cannot be
trusted (`E9P_ERR_SIZE`, which means framing is lost).

## 2. Core state machine (proposed, issue #1 step 2)

Not yet implemented. Shape agreed for review before coding.

```c
typedef enum { E9P_DONE, E9P_PENDING, E9P_DROP } e9p_result;

typedef struct e9p_config {        /* all limits are compile-time or init-time */
    uint32_t msize_max;            /* >= 4096; rx and tx buffers are this big  */
    uint8_t  max_fids;             /* default 32                                */
    uint8_t  max_pending;          /* 0 in v1; >0 enables deferred replies (#4) */
} e9p_config;

/* Caller owns all memory. e9p_session_size(cfg) tells how much is needed. */
size_t   e9p_session_size(const e9p_config *cfg);
e9p_status e9p_session_init(void *mem, size_t mem_len, const e9p_config *cfg,
                            const e9p_provider *prov, void *prov_ctx);

/* One complete T-frame in, at most one R-frame out. */
e9p_result e9p_session_handle(e9p_session *s,
                              const uint8_t *rx, size_t rx_len,
                              uint8_t *tx, size_t tx_cap, size_t *tx_len);
```

`E9P_PENDING` is reserved so that blocking reads (#4) do not change the
signature; v1 never returns it. `E9P_DROP` tells the transport to close the
connection (framing lost, protocol violation that cannot be answered).

### Provider (proposed)

Nodes are static `const` descriptors in flash, referenced by index, with
stable qid paths:

```c
typedef struct e9p_node {
    const char *name;     uint16_t parent;   /* index; root is 0          */
    uint32_t mode;                           /* DMDIR | 0444 etc.         */
    uint16_t id;                             /* user tag, also qid.path   */
} e9p_node;

typedef struct e9p_provider {
    const e9p_node *nodes; uint16_t n_nodes;
    /* Fill buf[0..count); return bytes read (0 = EOF) or negative errno-like. */
    int32_t (*read)(void *ctx, const e9p_node *n, uint64_t off,
                    uint8_t *buf, uint32_t count);
    int32_t (*write)(void *ctx, const e9p_node *n, uint64_t off,
                     const uint8_t *buf, uint32_t count);
    /* Optional: error text for Rerror; may be NULL. */
    const char *(*errstr)(void *ctx, int32_t err);
} e9p_provider;
```

Open questions for the coordinator: signed error codes versus returning an
`ename` string; whether `read` may write straight into the tx buffer at
`E9P_RREAD_DATA_OFF` (the codec already supports it, so a provider never
needs a bounce buffer); whether dynamic directories are needed before the
ESP32 milestone (the current proposal says no).

## Change log

- 2026-12-13: codec header introduced (issue #1, step 1).

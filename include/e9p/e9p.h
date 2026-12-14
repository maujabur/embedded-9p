/* SPDX-License-Identifier: MIT */
/*
 * e9p.h - portable 9P2000 session core: state machine, FID table and the
 * resource-provider interface.
 *
 * STATUS: first implementation (issue #1, step 2). Interface is unstable
 * until the first tagged release; changes are logged in docs/interfaces.md.
 *
 * Layering:   transport  ->  e9p_session_handle()  ->  provider callbacks
 *             (bytes)        (this file; uses e9p_codec.h)   (your resources)
 *
 * The core never allocates, never performs I/O and never blocks. All memory
 * is supplied by the caller (see "Memory ownership"). No POSIX, no ESP-IDF.
 *
 * THREADING: a session is NOT thread-safe. All calls on one session
 * (e9p_session_handle, e9p_session_reset, accessors) and all provider
 * callbacks run on the caller's thread. Different sessions are independent
 * but share the same provider/ctx unless the application separates them.
 * Provider callbacks must not block and must not call back into the session.
 *
 * Memory ownership
 *  - Session memory: the caller provides two ordinary, correctly typed
 *    objects: one `e9p_session` and an array of `e9p_fid` (capacity >=
 *    max_fids). Declare them statically or on the stack, or obtain them from
 *    an allocator as those types (malloc/calloc results are suitably
 *    aligned). Do not carve them out of a byte or uint64_t buffer: that
 *    would violate C's effective-type rules. They must stay valid and
 *    otherwise untouched until the session is discarded. The core never
 *    allocates. The header is usable from C99 and C++.
 *  - rx/tx buffers: owned by the caller, passed per call. The core keeps no
 *    pointer into them after e9p_session_handle() returns. The static node
 *    table and the owner string must outlive the session (flash is fine).
 */
#ifndef E9P_H
#define E9P_H

#include "e9p/e9p_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Limits ---------------------------------------------------------- */

/* Smallest msize the core supports; below this an Rerror might not fit.
 * NOTE: the Linux client itself needs >= E9P_MIN_MSIZE_LINUX (4096). */
#define E9P_MSIZE_MIN 256u
/* Client-visible I/O header overhead, as used by Linux (P9_IOHDRSZ). The
 * core reports iounit = msize - E9P_IOHDRSZ in Ropen. */
#define E9P_IOHDRSZ 24u
#define E9P_NAME_MAX 255u

/* ---- Error codes used between provider and core ---------------------- */

/* Providers report failure as a NEGATIVE value: return -E9P_E_ACCES.
 * The core converts each code to an Rerror string. The strings are chosen
 * from the table in the Linux client (net/9p/error.c) so that v9fs maps
 * them to the intended errno; an unknown string would become ESERVERFAULT. */
enum e9p_err {
    E9P_E_OK = 0,
    E9P_E_PERM,     /* "Operation not permitted"       EPERM    */
    E9P_E_ACCES,    /* "permission denied"             EACCES   */
    E9P_E_NOENT,    /* "file not found"                ENOENT   */
    E9P_E_IO,       /* "i/o error"                     EIO      */
    E9P_E_INVAL,    /* "Invalid argument"              EINVAL   */
    E9P_E_BUSY,     /* "Device or resource busy"       EBUSY    */
    E9P_E_NOSPC,    /* "No space left on device"       ENOSPC   */
    E9P_E_NOTDIR,   /* "not a directory"               ENOTDIR  */
    E9P_E_ISDIR,    /* "Is a directory"                EISDIR   */
    E9P_E_ROFS,     /* "read only file system"         EROFS    */
    E9P_E_NOSYS,    /* "Function not implemented"      ENOSYS   */
    E9P_E_NOTSUP,   /* "Operation not supported"       EOPNOTSUPP */
    E9P_E_AGAIN,    /* "Resource temporarily unavailable" EAGAIN */
    E9P_E_TIMEDOUT, /* "Connection timed out"          ETIMEDOUT  */
    E9P_E_MSGSIZE,  /* "Message too long"              EMSGSIZE */
    E9P_E_BADFID,   /* "fid unknown or out of range"   EBADF    */
    E9P_E_FIDINUSE, /* "fid already in use"            EBADF    */
    E9P_E_BADUSE,   /* "bad use of fid"                EBADF    */
    E9P_E_MFILE,    /* "Too many open files"           EMFILE   */
    E9P_E_BADDIROFF,/* "bad offset in directory read"  ESPIPE   */
    E9P_E_PROTO,    /* "protocol botch"                EPROTO   */
    E9P_E_BADMODE,  /* "illegal mode"                  EINVAL   */
    E9P_E_NAME,     /* "illegal name"                  ENAMETOOLONG */
    E9P_E_WSTAT,    /* "wstat prohibited"              EPERM    */
    E9P_E_AUTH,     /* "authentication failed"         ECONNREFUSED */
    E9P__COUNT
};

/* Text for an e9p_err value (never NULL; unknown values give the i/o error
 * text). Exposed so transports and tests can log what the client will see. */
const char *e9p_err_text(int code);

/* ---- Static resource tree -------------------------------------------- */

/* A node is a constant descriptor that may live in flash.
 *
 * Identity and qid: a node is identified by its INDEX in the table. The core
 * assigns qid.path = index + 1 and qid.version = 0; applications never
 * choose qid values. `app_id` is the application's own handle (opcode, GPIO
 * logical id, ...) and is never sent on the wire. Rationale: qid.path must be
 * unique per file and stable for the lifetime of a mount, which the table
 * index guarantees by construction, while an application id may legitimately
 * repeat (two nodes reading the same sensor). Reordering the table between
 * firmware versions changes qids; that is harmless across remounts.
 *
 * Table rules (checked by e9p_session_init, else E9P_ERR_TREE):
 *  - node 0 is the root: a directory, parent == 0.
 *  - for every other node, parent < its own index and parent is a directory
 *    (so the tree is acyclic by construction).
 *  - name is non-NULL, 1..E9P_NAME_MAX bytes, without '/', not "." or "..".
 *  - sibling names are unique.
 *  - mode is E9P_DMDIR (for directories) | permission bits 0777, nothing else.
 *  - flags contains only known E9P_NF_* bits and only on files.
 *  - name and owner are well-formed UTF-8 (see e9p_utf8_valid).
 *
 * Permissions: there is no authentication, so every client is the same
 * principal. The core enforces ONLY the "other" bits (0004 read, 0002 write,
 * 0001 execute/search); owner and group bits are informational. */
typedef struct e9p_node {
    const char *name;   /* ignored for the root (reported as "/") */
    uint32_t mode;
    uint16_t parent;
    uint32_t app_id;
    uint32_t flags;     /* E9P_NF_*; 0 = finite content (appended in M001) */
} e9p_node;

/* Node flags. Truncation policy (single, enforced by the core; see
 * "truncate" below):
 *  - default (0): FINITE CONTENT. Truncation (Topen|OTRUNC, Twstat length)
 *    is delegated to provider->truncate. Without that callback truncation is
 *    refused with "Operation not permitted"; it is never silently accepted.
 *  - E9P_NF_CMD: COMMAND/STATE resource without stored content (a write-only
 *    sink, an actuator that takes "0"/"1"). Truncation to length 0 is an
 *    explicit successful no-op and provider->truncate is NOT called; any
 *    other length is refused with "wstat prohibited". */
#define E9P_NF_CMD 0x1u

/* Provider callbacks. All optional except where noted.
 *
 * read:  fill buf[0..count) and return the number of bytes produced, or 0
 *        for end of file, or -E9P_E_x. `buf` points into the transmit buffer
 *        (no intermediate copy); it is valid only during the call. Returning
 *        more than `count` is a provider bug and is reported as an i/o error.
 *        `offset` is client-controlled; a read at or beyond the end of the
 *        current content must return 0. Called only for non-directory nodes
 *        opened for reading.
 * write: consume buf[0..count) and return the number of bytes accepted
 *        (<= count), or -E9P_E_x. `buf` points into the receive buffer and is
 *        valid only during the call. Called only for nodes opened for writing.
 *        A write of count == 0 is delivered (some resources use it).
 * open:  called before a fid becomes open; return 0 to allow or -E9P_E_x.
 *        `mode` is the Topen mode with OTRUNC and ORCLOSE cleared: truncation
 *        is performed by the core through `truncate` AFTER open succeeds, so
 *        a vetoed open has no side effect. A NULL `open` means "acquisition
 *        always succeeds": the fid becomes open without a call, and `clunk`
 *        (if present) is still called for it exactly once.
 * clunk: called exactly once for every fid whose open succeeded (with or
 *        without an `open` callback), when that fid is clunked, removed or
 *        discarded by a session reset, and once when the core rolls back an
 *        open because `truncate` failed. Never fails.
 *
 * truncate: optional. THE single truncation hook for finite content, called
 *        for both a Twstat whose only live fields are length (and optionally
 *        atime/mtime; what Linux sends for open(O_TRUNC) and truncate(2)) and
 *        for Topen|OTRUNC (length 0, after `open` succeeded). The core has
 *        already checked that the node is a file with the "other" write bit.
 *        Return 0 or -E9P_E_x. Not called for E9P_NF_CMD nodes (no-op there).
 *        NULL on a finite-content node: truncation is refused with
 *        "Operation not permitted".
 *        PROVIDER OBLIGATION: a call that returns an error MUST leave both the
 *        content and the length unchanged. The core cannot restore bytes; it
 *        only undoes the logical open (clunk) and reports the error. A
 *        provider that cannot guarantee this must validate before it mutates.
 *        The core makes exactly one attempt per request, never retries, and
 *        does not call `truncate` again on the error path.
 *        Open plus truncate is NOT atomic with respect to other sessions: a
 *        concurrent session can observe the node opened but not yet truncated.
 *        The core is synchronous; this matters only if sessions on different
 *        threads share provider state.
 * length: optional, appended after truncate. Returns the length to report in
 *        Tstat and in directory entries for a FILE node (never called for
 *        directories, which report 0). NULL: every file reports 0, the
 *        behaviour before this field existed. It must not fail or block.
 *        Consistency rules between stat, read, write and truncate are in
 *        docs/semantics.md ("Resource kinds and length"); in short, for finite
 *        content the length is exactly what a read from offset 0 returns before
 *        end of file, and a state that changes between calls should report a
 *        fixed width or 0, not its momentary size.
 *
 * A NULL read or write on a node that is opened for it yields "Function not
 * implemented". */
typedef struct e9p_provider {
    const e9p_node *nodes; /* required */
    uint16_t n_nodes;      /* >= 1 */
    const char *owner;     /* uid/gid/muid in stat; NULL -> "e9p" */
    int32_t (*read)(void *ctx, const e9p_node *n, uint64_t offset,
                    uint8_t *buf, uint32_t count);
    int32_t (*write)(void *ctx, const e9p_node *n, uint64_t offset,
                     const uint8_t *buf, uint32_t count);
    int32_t (*open)(void *ctx, const e9p_node *n, uint8_t mode);
    void (*clunk)(void *ctx, const e9p_node *n);
    int32_t (*truncate)(void *ctx, const e9p_node *n, uint64_t length);
    uint64_t (*length)(void *ctx, const e9p_node *n);
} e9p_provider;

/* ---- Session --------------------------------------------------------- */

typedef struct e9p_config {
    uint32_t msize_max;   /* >= E9P_MSIZE_MIN; rx AND tx buffers must be at
                             least this big. Linux needs >= 4096.          */
    uint16_t max_fids;    /* >= 1; recommended 64, reduced profile 32    */
    uint16_t max_pending; /* reserved for deferred replies; MUST be 0 now  */
} e9p_config;

/* Per-FID record (public only so the caller can declare the table). */
typedef struct e9p_fid {
    uint32_t fid;
    uint32_t dir_off;  /* directory: offset the next read must use  */
    uint16_t node;     /* index into provider->nodes                */
    uint16_t dir_idx;  /* directory: next node index to examine     */
    uint8_t flags;     /* private */
    uint8_t rsv[3];
} e9p_fid;

/* Session header. Fields are private; use the accessors. */
typedef struct e9p_session {
    const e9p_provider *prov;
    void *ctx;
    e9p_fid *fids;
    uint32_t msize_max;
    uint32_t msize;      /* negotiated; 0 until a successful Tversion */
    uint16_t max_fids;
    uint16_t nfids;
    uint16_t peak_fids;
} e9p_session;

/* Static allocation example (footprint: sizeof(e9p_session) +
 * 32 * sizeof(e9p_fid)):
 *     static e9p_session sess;
 *     static e9p_fid fids[32];
 *     e9p_session_init(&sess, fids, 32, &cfg, &prov, ctx);
 */

typedef enum e9p_result {
    E9P_DONE = 0,  /* reply (possibly Rerror) is in tx[0..*tx_len)      */
    E9P_PENDING,   /* RESERVED: provider will complete later; never
                      returned while max_pending == 0                   */
    E9P_DROP       /* no reply; the transport must close the connection:
                      framing is lost or the call was misused           */
} e9p_result;

/* Initialise a session in caller-provided typed objects.
 *   E9P_ERR_ARG    NULL pointers, msize_max < E9P_MSIZE_MIN,
 *                  max_fids == 0, max_pending != 0
 *   E9P_ERR_ALIGN  `s` or `fids` not suitably aligned for its type (misuse:
 *                  the objects were not declared or allocated as their type)
 *   E9P_ERR_NOSPACE fid_cap < cfg->max_fids
 *   E9P_ERR_TREE   node table violates the rules above
 * Both objects are zeroed (only max_fids entries of `fids` are used and
 * cleared). Re-initialising a live session discards it WITHOUT calling the
 * provider's clunk; call e9p_session_reset first. `prov` and its tables must
 * outlive the session. On error the objects are left unmodified.
 *
 * API change (M001): replaces init(void *mem, size_t mem_len, ..., out);
 * E9P_SESSION_MEM, E9P_SESSION_STORAGE and E9P_MEM_ALIGN were removed. */
e9p_status e9p_session_init(e9p_session *s, e9p_fid *fids, size_t fid_cap,
                            const e9p_config *cfg, const e9p_provider *prov,
                            void *ctx);

/* Discard all session state, as Tversion does: every fid is clunked (the
 * provider's clunk is called for open ones) and the session returns to the
 * "no version negotiated" state. The transport MUST call this when its
 * connection ends, so provider resources are released. Idempotent. */
void e9p_session_reset(e9p_session *s);

/* Process ONE complete T-frame.
 *   rx, rx_len  exactly one frame, as delimited by e9p_frame_size().
 *   tx, tx_cap  reply buffer; tx_cap must be >= msize_max (else E9P_DROP).
 * Always produces a reply for a well-framed request: failures become Rerror.
 * E9P_DROP is returned when no meaningful reply is possible: size/framing
 * errors, rx_len beyond the current msize, or invalid arguments. The session
 * is left consistent in every case. */
e9p_result e9p_session_handle(e9p_session *s, const uint8_t *rx, size_t rx_len,
                              uint8_t *tx, size_t tx_cap, size_t *tx_len);

/* Accessors. peak_fids is the high-water mark since init, to size max_fids
 * from a real Linux session (see docs/review.md item C4). */
uint32_t e9p_session_msize(const e9p_session *s);   /* 0 = not negotiated */
uint16_t e9p_session_fids_in_use(const e9p_session *s);
uint16_t e9p_session_fids_peak(const e9p_session *s);

#ifdef __cplusplus
}
#endif

#endif /* E9P_H */

# Critical review of the initial architecture

Reviewer: agent 001. Scope: README, `docs/architecture.md`, issues #1 to #5.
Sources for kernel behavior are the Linux `net/9p` and `fs/9p` files read on
2026-12-13 (master). Anything marked **[unverified]** is a hypothesis that
must be tested against a real v9fs mount in issue #2.

## Verdict

The direction is sound: 9P2000 (not .L), a transport-agnostic core, bounded
resources and "do not claim Linux compatibility before testing it". The
points below refine or correct specific numbers and sequencing.

## Confirmed by kernel source

1. **msize 4096 is a hard floor, not an example.** `p9_client_version()`
   rejects an Rversion with `msize < 4096`, and `p9_client_create()` rejects
   a client msize below 4096. AD-003 lists "4 KiB max msize" as an example
   value; it is in fact the *smallest* value Linux will mount with. The
   server cannot go lower, and every buffer must be at least 4096 bytes.
2. **Version string.** The client sends `9P2000` (upper case P) for
   `version=9p2000`, and accepts any Rversion string that starts with
   `9P2000` (prefix match; `9P2000.u` and `.L` are checked first). If a client
   proposes `9P2000.u` or `.L`, the server must answer `9P2000`, and if it
   knows no common version it must answer Rversion `unknown`, not Rerror.
3. **Message-level limits.** `P9_MAXWELEM` is 16, `P9_IOHDRSZ` is 24: the
   client sizes reads and writes at `msize - 24`, and readdir buffers
   likewise. A server may therefore advertise iounit/msize smaller than the
   client's request and the client adapts (`if (msize < c->msize) c->msize =
   msize`).
4. **Legacy stat has no extension fields.** With plain 9P2000 the client
   parses stat as `wwdQdddqssss` and stops. No `n_uid`, no extension string.
5. **Attach with no auth.** The default `afid` is `~0` (NOFID). The server
   must accept `afid == NOFID` and need not implement Tauth (answer Rerror).

## Corrections and additions to the draft

### C1. Reserve the "deferred reply" outcome in the core API now (AD-002, issue #4)
Issue #4 says not to add blocking reads until outstanding tags are handled.
That is right, but the core's *call shape* must allow it from the start, or
adding `/events` later breaks every provider and transport. Proposed shape
in [interfaces.md](interfaces.md): a handler returns `DONE` (reply in tx
buffer), `PENDING` (provider will complete later), or `DROP`. v1 may never
return `PENDING`; the enum value exists so the signature does not change.

### C2. Tversion is a session reset
Tversion must abort all outstanding requests and clunk every fid. The draft
only lists it as negotiation. This is the cheapest correct recovery path
after a stale connection, so it should be tested explicitly.

### C3. "One client on an initial ESP32" needs an eviction policy (AD-003, #4)
If a Linux host reboots or loses Wi-Fi, the device may still hold a
half-open TCP connection and refuse the reconnect because its only slot is
taken. A policy is needed: either the newest connection evicts the oldest
(simple, fits a single-operator bench), or TCP keepalive reaps dead peers.
Recommendation: configurable limit, default 1, **newest wins**, plus
keepalive in the transport. Sessions never share fids across connections.

### C4. FID budget of 16 is probably too small **[unverified]**
v9fs keeps a fid per cached dentry plus one per open file, and with default
`access=user` it may issue one Tattach (one root fid) per distinct local
uid. A seven-node tree walked by `ls -l`, a shell and a second user can
exceed 16. Proposal: default 32, configurable, Rerror `"too many fids"` on
exhaustion, and measure peak fids during the issue #2 smoke test.

### C5. Open with OTRUNC must succeed on synthetic writable files **[unverified]**
`echo 1 > /mnt/gpio/led` makes the shell open with `O_TRUNC`. v9fs forwards
that to Topen as `OTRUNC`. If the provider rejects it, the redirect fails
before the write. Rule: for synthetic files, `OTRUNC` is accepted and is a
no-op; Tcreate and Twstat are refused with Rerror. Linux issues Twstat for
chmod/utimes/truncate: refusing is acceptable but must give an Rerror
(never silence), and `touch` failing is expected.

### C6. Directory reads need a per-fid cursor (AD-001)
9P2000 directory data is a concatenation of whole stat structures. A read at
offset N is valid only if N is 0 or the offset after a previous read on the
same fid; entries must never be split across reads. This requires state per
open directory fid (next offset and entry index), which belongs in the FID
table, and one more reason not to let providers freely seek. Count smaller
than one entry must return Rerror, not 0 bytes (0 means end of directory).

### C7. Dynamic files and `length` / `qid.version` **[unverified]**
Synthetic files report `length = 0` and `qid.version = 0`. With
`cache=none` the kernel should not rely on either, but whether `cat` and
`tail` terminate correctly on length-0 files must be confirmed. Provider
rule: a read at `offset >= current_length` returns 0 bytes, so `cat` ends
after one data read and one empty read.

### C8. Order of the five issues
Issue #2 (mount smoke test) is the real validation of issue #1. I suggest
delivering #1 in two reviewable steps (codec, then state machine) and
starting a minimal #2 as soon as Tversion/Tattach/Twalk/Tstat work, so the
FID and directory assumptions above are tested early, not after the state
machine is "finished".

### C9. Golden vectors need an independent source
The golden bytes in `tests/test_codec.c` were derived by hand from the
manual; the codec and its tests share an author. Cross-check them against an
independent implementation (the v9fs kernel client in #2, or the plan9port
`9p` client / libixp) before treating them as authoritative.

## Open items for the coordinator

- **License.** The repository has no LICENSE file. Contributions are
  currently unlicensed. Needs a decision (suggested: MIT or BSD-2-Clause for
  maximum reuse in firmware).
- **Codec dialect.** Plain 9P2000 only. 9P2000.u adds n_uname and stat
  extension fields; do we want it later for non-Linux clients?
- **Name rules.** Where do we reject `/`, `.` and `..` in walk names?
  Proposed: the state machine, not the codec (codec only forbids NUL).

## Status after coordinator decisions (005, 2026-12-13)

| Item | Outcome |
|---|---|
| License | MIT adopted (`LICENSE`, SPDX headers). |
| Dialect | 9P2000 only; evolution policy in interfaces.md section 4. |
| C1 deferred reply | `E9P_PENDING` and `max_pending` reserved; lifecycle designed in interfaces.md section 3; not implemented. |
| C2 Tversion reset | Implemented and tested (provider `clunk` runs for open fids). |
| C3 newest-wins | **Withdrawn.** Replaced by configurable admission policies and keepalive analysis in [transport.md](transport.md). Default proposal is to keep the existing session. |
| C4 fid budget | Default 32, configurable; `e9p_session_fids_peak()` added for measurement. **Measured in #2 (linux-mount.md):** 3 fids for sequential ls/stat/cat, 12 with 8 parallel workers, 32 (full) with 24 files open at once. No per-uid attach with `version=9p2000` (kernel reports `access=any`). |
| C5 OTRUNC | Accepted as a no-op on writable files, **but the mechanism was wrong**: the Linux client truncates with a length-only Twstat, which the core refused (EPERM on `echo 1 > led`). Fixed in #2 (`52e556f`): provider `truncate` hook. |
| C6 directory cursor | Implemented and tested (rewind, chained offsets, no split entries). |
| C7 length 0 | Implemented (`length = 0`). **Measured in #2:** `cat` and `dd` terminate correctly; `tail` and `tail -n/-c` work; `tail -f` repeats the text with `file truncated`; `>>` appends at offset 0. See linux-mount.md, proposal P1. |
| C8 early mount test | Done in #2. |
| C9 independent vectors | Partly met in #2: the Linux kernel client exercised version, attach, walk, open, read, write, clunk, stat, wstat, and directory reads; the TCP tests use a hand-written client that does not share the codec. Golden vectors were not cross-checked against a second implementation (plan9port/libixp not used). |
| Open name rules | Decided by 005: names are validated by the state machine and provider; `..` is handled per spec (see semantics.md). |

Findings from the second pass over the specification and kernel:

- **Fsync.** v9fs `fsync` sends a Twstat with every field "don't touch". The
  core accepts exactly that and refuses any real wstat.
- **Version later than ours.** A client proposing `9P2001` must be answered
  `9P2000` (version(9P)). The first draft answered `unknown`; fixed.
- **Search permission.** walk(9P) requires search permission per element.
  Implemented against the `other` execute bit.
- **Error strings.** The Linux client maps only the strings in its table to
  errno values; the core uses those strings exclusively.

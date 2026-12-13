# Protocol semantics implemented by the core

Behavior of `e9p_session_handle()` for every message, with the basis for each
choice. "Spec" is the 9P2000 manual (plan9port man pages `walk(9P)`,
`version(9P)`, `open(9P)`, `read(9P)`, `remove(9P)`, read 2026-12-13).
"v9fs" is the Linux client source (`net/9p`, `fs/9p`, master, same date).
Every row marked *tested* has a test in `tests/test_core.c`.

Error text is chosen from the string table in Linux `net/9p/error.c`; the
client translates only those strings into errno values, any other string
becomes `ESERVERFAULT`. The table is in `e9p_core.c` (`err_text`).

## Session rules

| Rule | Behavior | Basis |
|---|---|---|
| Before a successful Tversion, any other T-message | Rerror `protocol botch` | Spec: Tversion must come first |
| Tversion | Resets the session (all fids clunked, open ones reported to the provider's `clunk`), then negotiates | Spec: a version request aborts I/O and frees all fids |
| Version string | Text before the first `.` must be `9P` + four digits with value >= 2000; reply `9P2000`. Otherwise reply Rversion `unknown` (not Rerror). `9P2000.u`, `9P2000.L` and `9P2001` all get `9P2000` | Spec version(9P); v9fs prefix-matches `9P2000` |
| msize | Reply `min(client, msize_max)`. A client msize below `E9P_MSIZE_MIN` (256) gets Rerror `Invalid argument` | Spec: server msize <= client msize. v9fs itself requires >= 4096 |
| Tag on Tversion | Not enforced to be NOTAG; the reply echoes the request's tag | Lenient; v9fs sends NOTAG |
| Frame too large for msize, wrong size field, shorter than a header | No reply, `E9P_DROP` (framing is lost) | Cannot answer without a trusted header |
| Well-framed but malformed body (truncated field, NUL in a string, nwname > 16, count mismatch) | Rerror `protocol botch` with the request's tag | Stream is intact; client gets an answer |
| Undefined type (for example 106) | Rerror `Function not implemented` | |
| An R-message sent by a client | Rerror `protocol botch` | |

## Per message

| Message | Behavior | Basis |
|---|---|---|
| Tauth | Rerror `Operation not supported` | No authentication in this release |
| Tattach | `afid` must be NOFID, else Rerror `authentication failed`. `aname` must be `""` or `/`, else `file not found`. `uname` is accepted and ignored. New `fid` must be free (`fid already in use`) and not NOFID. Several attaches on one session are allowed, each uses one fid | v9fs default `afid` is ~0, default aname is `""` (`V9FS_DEFANAME`), default uname is `nobody`; `access=user` may attach more than once |
| Twalk | See below | Spec walk(9P) |
| Topen | See below | Spec open(9P) |
| Tcreate | Rerror `permission denied`; fid unchanged | Static tree |
| Tread (file) | Calls provider `read` with `count` clamped to `min(count, msize - 11)`. `count == 0` returns an empty Rread without calling the provider. Offset at or past the end is the provider's duty (returns 0) | Spec read(9P) |
| Tread (directory) | Whole stat entries only. Offset 0 rewinds; any other offset must equal the previous offset plus bytes returned, else Rerror `bad offset in directory read`. A count smaller than the next entry gives Rerror `Message too long`; a 0-byte reply always means end of directory | Spec read(9P) |
| Twrite | Calls provider `write` with the client's data. Zero-length writes are delivered. A provider result above `count` becomes `i/o error` | Spec read(9P) |
| Tclunk | Releases the fid; calls provider `clunk` if it had been opened | |
| Tremove | Releases the fid (clunk semantics) and then replies Rerror `permission denied` | Spec remove(9P): the fid is clunked even when removal fails |
| Tstat | Builds stat from the node: `length` 0, `atime`/`mtime` 0, `qid.version` 0, uid/gid/muid = provider `owner`, root is named `/` | |
| Twstat | Accepted if every field is "don't touch" (all ones / empty string). Also accepted: only `length` set, optionally with `atime`/`mtime`, on a file with the other-write bit: the provider's optional `truncate(length)` runs (error codes pass through); without it length 0 is a no-op and other lengths give `wstat prohibited`. Directories: `wstat prohibited`; read-only files: `permission denied`. Anything else, including times alone: `wstat prohibited` | v9fs `fsync` sends the blank wstat (`v9fs_file_fsync`, `v9fs_blank_wstat`). `open(O_TRUNC)` and `truncate(2)` arrive as the length-only form (**measured**, kernel 6.12.113, linux-mount.md) |
| Tflush | Rflush immediately: nothing is ever pending in this release | Reserved for #4, see interfaces.md |

## Twalk in detail

1. `fid` must exist and must not be open (`bad use of fid`).
2. `newfid` must not be NOFID. If `newfid != fid` it must be free and a slot
   must be available, otherwise Rerror (`fid already in use`, `Too many open
   files`). Capacity is checked before walking so nothing can fail after the
   decision is made.
3. Any element that is empty or contains `/` rejects the whole request with
   Rerror `illegal name`.
4. `nwname == 0` clones `fid` onto `newfid` (or does nothing if they are
   equal). The reply has `nwqid == 0`.
5. `nwname > 0` requires `fid` to be a directory (`not a directory`).
6. Elements are walked in order. Each step needs the search (`other`
   execute, 0001) bit on the directory being searched, else the step fails.
   `..` is the parent; the root's parent is the root. `.` is not a name in
   the protocol and is simply not found. A step through a non-directory
   fails.
7. If the first element fails: Rerror (`file not found`, or `permission
   denied` when the directory is not searchable). Nothing changes.
8. If a later element fails: Rwalk with `nwqid < nwname`. `newfid` is not
   created and `fid` is unchanged (also when `newfid == fid`).
9. If all elements succeed: `newfid` (or `fid` when equal) now names the
   result.

Decision: a `..` at the root returns the root's qid, so `nwqid == nwname`.
The spec says such a walk is "equivalent to a walk with no name elements"
but also that `nwqid` cannot be zero unless `nwname` is zero; returning the
root qid satisfies both readings of the second statement. **[unverified]**
against v9fs; the kernel normally resolves `..` itself.

## Topen in detail

- fid must exist and not be open (`bad use of fid`).
- Mode bits other than access (0-3), OTRUNC (0x10) and ORCLOSE (0x40) give
  `illegal mode`. ORCLOSE gives `permission denied` (no removal support).
- Directories accept OREAD and OEXEC only, without OTRUNC; otherwise
  `Is a directory`.
- Permission is checked against the `other` bits only (the core has no user
  identity): OREAD/ORDWR need 0004, OWRITE/ORDWR/OTRUNC need 0002, OEXEC
  needs 0001. Mode 0600 therefore means "no client may open it".
- OTRUNC on a writable synthetic file is accepted and is a no-op unless the
  provider's `open` acts on it. **Measured:** the Linux client does not rely on
  this; it truncates with a length-only Twstat (see Twstat above), and that
  is what keeps `echo 1 > led` working.
- The provider's `open` may veto with an error code; the fid stays closed
  and usable.
- Ropen: `qid` of the node, `iounit = msize - 24`.

## Failure atomicity

Every handler validates before it mutates. The three operations that change
the fid table are Tattach, Twalk and Tclunk/Tremove; each either completes
or leaves the table exactly as it was (or, for Tremove, releases the fid as
the spec requires). Provider callbacks that fail never leave a fid half
open. The random-session fuzzer checks after every request that the fid
count equals the number of used slots, fid numbers are unique, and open
fids equal provider `open` calls minus `clunk` calls.

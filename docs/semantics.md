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
| Well-framed but malformed body (truncated field, NUL or malformed UTF-8 in a string, nwname > 16, count mismatch) | Rerror `protocol botch` with the request's tag | Stream is intact; client gets an answer |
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
| Tread (directory) | Whole stat entries only. Offset 0 rewinds; any other offset must equal the previous offset plus bytes returned, else Rerror `bad offset in directory read`. A count smaller than the next entry gives Rerror `Message too long`; a 0-byte reply always means end of directory. The cursor moves only when the read succeeds: after any Rerror (including a refused restart at offset 0) the fid is exactly where the last successful read left it, and the client may continue from that offset | Spec read(9P) |
| Twrite | Calls provider `write` with the client's data. Zero-length writes are delivered. A provider result above `count` becomes `i/o error` | Spec read(9P) |
| Tclunk | Releases the fid; calls provider `clunk` if it had been opened | |
| Tremove | Releases the fid (clunk semantics) and then replies Rerror `permission denied` | Spec remove(9P): the fid is clunked even when removal fails |
| Tstat | Builds stat from the node: `length` from the provider's optional `length` callback (0 for directories and when the callback is absent), `atime`/`mtime` 0, `qid.version` 0, uid/gid/muid = provider `owner`, root is named `/` | |
| Twstat | Accepted if every field is "don't touch" (all ones / empty string). Also accepted: only `length` set, optionally with `atime`/`mtime`, on a file with the other-write bit: the single truncation policy applies (see "Topen in detail" below): finite content calls the provider's `truncate(length)` (error codes pass through), or gives `Operation not permitted` if there is none; `E9P_NF_CMD` nodes accept length 0 as a no-op and give `wstat prohibited` otherwise. Directories: `wstat prohibited`; read-only files: `permission denied`. Anything else, including times alone: `wstat prohibited` | v9fs `fsync` sends the blank wstat (`v9fs_file_fsync`, `v9fs_blank_wstat`). `open(O_TRUNC)` and `truncate(2)` arrive as the length-only form (**measured**, kernel 6.12.113, linux-mount.md) |
| Tflush | Rflush immediately: nothing is ever pending in this release | Reserved for #4, see interfaces.md |

## Resource kinds and length

The core cannot tell what a node means, so the provider has to report a length
that is true for the kind of resource it exposes. The Linux client uses the
length it gets from `stat` for `O_APPEND` (writes land at that offset), for
`tail` (seeks from the end and detects "truncation"), for `cp`/`mmap` and for
`ls -l`. With `cache=none` it re-reads it on every `stat`, so a changing value
is seen at once. All of this was measured (docs/linux-mount.md, section 8).

| Kind | Example | What `length` must be | What the client does |
|---|---|---|---|
| **Finite content** | `version`, `pattern`, `scratch` | Exactly the number of bytes a read from offset 0 returns before end of file, at that moment | `cat`, `cp`, `tail -n/-c`, `mmap` correct. `scratch` also supports `>>`, `truncate`, and `tail -f` shows appended lines once each |
| **Instantaneous state** | `led`, `button`, `status` | A FIXED width, equal to the bytes every read returns (format the value to constant width). If no constant width exists, report 0 | `cat` always right. `tail -f` prints the first value and then shows nothing: a changed value of the same size is invisible to it (measured) |
| **Event stream** (future, issue #4) | `events` | 0, with blocking reads | Not implemented. `tail -f` cannot follow a stream through the length either way |

Rules for consistency between the four operations on one node:

1. **stat and read.** For finite content, a read at offset >= `length` returns 0
   bytes and a read below it returns data. If the content can change between
   `stat` and `read`, either keep it fixed-width or report 0; a length that is
   smaller than what a read returns makes some tools stop early, one that is
   larger makes them read zeros or an error.
2. **stat and write.** After a successful write of `n` bytes at `off`, `length`
   is at least `off + n` (finite content). A refused write (error return)
   changes neither the content nor the length. A write to state may leave the
   length constant.
3. **stat and truncate.** After a successful `truncate(L)`, finite content has
   `length == L`; growing zero-fills. State and command nodes are flagged
   `E9P_NF_CMD`: the core makes `truncate(0)` a no-op there (the length stays
   the fixed width) and refuses other lengths. A truncate that returns an error
   must change neither content nor length: this is a PROVIDER obligation (the
   core vetoes before calling and undoes the logical open afterwards, but it
   cannot restore bytes). Topen|OTRUNC is open then truncate and is not atomic
   across concurrent sessions.
3a. **empty writes.** A write of 0 bytes is delivered to the provider, but for
   finite content it must change neither content nor length, whatever the
   offset (`scratch` previously zero-filled up to the offset: audit C06,
   fixed in `examples/synth.c`).
4. **Directories** report 0 and are never passed to the callbacks above.

The core does not enforce these rules. The synthetic provider (`examples/synth.c`)
follows them and the tests check it.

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
- Truncation (OTRUNC here, length-only Twstat elsewhere) follows one policy,
  enforced in the core. Finite content (default): `provider->truncate(0)`; with
  no hook, `Operation not permitted` and nothing is called or changed.
  `E9P_NF_CMD` node (command, sink, instantaneous state): an explicit no-op
  success. **Measured:** the Linux client truncates with a length-only Twstat
  and never relies on OTRUNC, so `echo 1 > led` works through the CMD rule.
- Order for OTRUNC: permissions and kind, then the provider's `open` (with the
  mode minus OTRUNC), then `truncate(0)`. A failed `open` therefore has no
  truncation side effect. A failed `truncate` after a successful `open` calls
  `clunk` and leaves the fid unopened. The pair is not atomic (a provider
  shared between threads can observe the gap).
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

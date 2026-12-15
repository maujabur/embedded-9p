# Write-error propagation to the Linux client: diagnostic instrument (M002-G)

Status: **prepared, not executed.** No mount, no privileged command, no kernel
or mount-option change was made to produce this. It answers the six zero-byte
`write`/`pwrite` returns of the first Linux validation (M002-F phase A, SHA
`65fa7619a1a0762ae2026511ecf674bb5c1cee83`, diagnosis
`coordination/reports/20261215-0140_codex_m002f-a-diagnostico.md`) by making the
next run able to say *which call* carried the error, if any, and what the server
and the state did meanwhile. It changes no expectation and no server behaviour.

## What did not change

* The criteria are the historical ones. `expect_errno` still demands the
  intended stage and errno, the server's Rerror inside the probe's own log
  window, an unchanged state, a working session and one connection. A write
  that returns **0 bytes** (or any short count) for a positive request is
  `status=short`, exit 3: it is never accepted as a refusal, with or without a
  later error.
* The server's semantics, the kernel, the mount options and the earlier results
  are untouched. The first-run FAIL stays a FAIL.

## What was added

1. **Probe, call by call** (`tests/errno_probe.c`). With `E9P_PROBE_DIAG=<file>`
   every call appends one line `DIAG v1 step=<call> ret=<value returned>
   errno=<NAME|-> [off=] [want=]`: the return value, the number of bytes written
   (`ret` of write/pwrite), the errno only when `ret < 0`, and the result of
   `close` as its own line (previously ignored after a short or failed write).
   The `RESULT` line, exit codes and grammar are unchanged. Data is never
   recorded, only its length. New operation
   `wseq PATH FLAGS OFFSET DATA [fsync]`: open, **one** write (`OFFSET` `-` =
   `write(2)`, a number = `pwrite(2)`), then `fstat`, optional `fsync`, `close`,
   all attempted even after a failed or short write so that a deferred error has
   a place to show. `DATA` `@N` means N bytes (1..65536); an empty write is a
   usage error. A privileged probe never receives the variable.
2. **Oracle: three verdicts** (`tests/lib_errno_oracle.sh`). `client` (what the
   process saw), `protocol` (the expected Rerror in the window; `n/a` when none
   is demanded), `state` (session, contents, absent paths, same connection).
   All three must pass. A functional failure of `client` no longer hides the
   others: the protocol and state checks still run, provided `SAFE` (a function
   supplied by the script) says the mount is still exactly ours with nothing
   below it. When it does not, `state=SKIPPED`, the case fails, and no further
   operation is made on the mount.
3. **Records** (`DIAG_DIR`, `$OUT/diag/NNN-<case>.txt`): probe arguments (data
   replaced by its length), probe exit status and raw output, the DIAG lines, the
   log window `n0..n1` with the server's own lines, state before/after, verdicts.
4. **Server log** (`src/posix/e9p_tcp.c`, only with `-v`): each request/reply line
   ends with ` [tag=N fid=F off=O count=C rcount=R]` for the request types that
   carry them (fid: walk, open, create, read, write, clunk, remove, stat, wstat;
   off/count: read and write; rcount: the count in Rread/Rwrite). Identifiers and
   numbers only, bounds-checked against the frame's declared size; the existing
   text is a prefix of the line and unchanged (the oracle and `lib_msize.sh`
   match it). This is the only change outside `tests/`, it formats nothing but
   those numbers, and it changes no reply.
5. **Phase `wdiag`** of `tests/mount_smoke.sh`: the minimal trial below.

## The trial (phase wdiag): immediate vs deferred error

Same privileges as phase `functional` minus the three root probes. Items 1-5, 7
and 9 of the list in [linux-mount-m002.md](linux-mount-m002.md) section 0 (and 8
only as the documented recovery after a failed plain umount). No netns, tc,
sysctl, installation or module option. **Not run; needs 00i's explicit
authorization of exactly that list and a 005 release.**

```
tests/mount_smoke.sh -p wdiag          # same defaults as the functional run
```

Cases, each independent (its own descriptor), none stops the others:

| Group | Case | Intent |
|---|---|---|
| controls | LED `1\n` via write(); scratch 1 byte, 4072 bytes, 4072 bytes + fsync at offset 0 | valid writes must succeed; sizes 1 and iounit (4096 - 24) |
| refusal | LED `2\n` via write(); same + fsync; LED `x` | server refuses (Rerror 118 `Invalid argument`); expected EIO at `write` |
| refusal | scratch 1 byte at 16384; 4096 at 16384; 4096 at 16384 + fsync (scratch full) | server refuses `No space left on device`; expected ENOSPC at `pwrite` |

How to read a record:

| `write`/`pwrite` ret | `fsync` / `close` | Meaning |
|---|---|---|
| -1, errno E | any | **immediate** error reached the process |
| 0 or < want | -1 | the immediate error was lost; a **deferred** one appeared later (which call, which errno) |
| 0 or < want | 0 | no error reached the process at all; the server's Rerror is visible only in the log (protocol=PASS, client=FAIL) |
| = want | any | the server accepted the data (compare with state) |

Verdicts per case: `client` (propagation to the process), `protocol` (the server
answered as intended, with tag/fid/offset/count to match it), `state` (nothing
changed). The same line is printed in `results.txt`.

## Not part of this trial

Comparing a single call with Bash/`dd` under tracing (`strace`), a different
kernel or mount options, and reproducing outside this host for the 9p/netfs
maintainers all need their own authorization and review (diagnosis, "Proposta a
005"). Nothing here claims that the kernel is at fault: the diagnosis names it as
the main hypothesis, from static reading of the sources, not from observation.

## Tests that exist now (unprivileged)

`tests/test_errno_oracle.sh` (verdicts, zero-byte return, SAFE, records without
payload, `wseq` on `/dev/full` and `/dev/null`, usage errors),
`tests/test_tcp.c` (`test_log_correlation`: tag/fid/offset/count present, payload
absent, historical text intact), `tests/test_script_e2e.sh` (phase `wdiag` runs
its lifecycle and, on a plain directory where nothing can be refused, fails every
refusal case with three separate verdicts and ten records).

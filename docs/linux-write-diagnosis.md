# Write-error propagation to the Linux client: diagnostic instrument (M002-G)

Status: **prepared, corrected after audit M002-H (M002-I), not executed.** No mount, no privileged command, no kernel
or mount-option change was made to produce this. It answers the six zero-byte
`write`/`pwrite` returns of the first Linux validation (M002-F phase A, SHA
`65fa7619a1a0762ae2026511ecf674bb5c1cee83`, diagnosis
`coordination/reports/20261215-0140_codex_m002f-a-diagnostico.md`) by making the
next run able to say *which call* carried the error, if any, and what the server
and the state did meanwhile. It changes no expectation and no server behaviour.

M002-I corrects the instrument after the independent audit
[M002-H](../coordination/audits/20261215-1612_codex_m002h-wdiag.md) (findings
H1-H5). What changed is listed in "Corrections of M002-I" below; the criteria,
the server and the historical result of M002-F A (65 passed, six failed) are
untouched.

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
tests/mount_smoke.sh -p wdiag          # parameters fixed as above (see the interactive procedure)
```

Fixed parameters (those of M002-F A; the script enforces them, it does not
default them): `MSIZE=8192`, `EXPECT_NEGOTIATED=4096`, server
`--msize 4096 --conns 1 --waiting 1`, no `-o`. Anything else is refused before
anything is created, and a negotiation other than 8192 -> 4096 on the wire stops
the run before the first diagnostic write. With 4096 negotiated, the iounit is
4096 - 24 = 4072: a 4072-byte write is exactly one full request, and a 4096-byte
write may travel as 4072 + 24.

Cases, each independent (its own descriptor), none stops the others (a
structural failure does: see below):

| Group | Case | Intent |
|---|---|---|
| controls | LED `1\n` via write(); scratch 1 byte (`A`), 4072 bytes (`B`), 4072 bytes + fsync (`C`) at offset 0 | valid writes must succeed; sizes 1 and iounit (4096 - 24). Each uses a different fill character, so the expected content differs from the reference and from the other controls |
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

## Corrections of M002-I (audit M002-H)

| Finding | What was wrong | What the instrument does now | Regression tests |
|---|---|---|---|
| H1 safety | `require_mounted` checked only the initial identity; `SAFE` was consulted only after a negative probe, so controls and the next cases wrote on a mount that had lost its identity or acquired a descendant | `SAFE` (registered identity, no descendant, readable table) is consulted before every preparation, before the preconditions of every case, again immediately before the probe, and after it. Loss of trust before the probe runs nothing (not even the session check). Loss at any point calls the script's stop hook: the body ends and only the protected cleanup (identity-checked umount) follows. Applies to every phase that uses the oracle, not only wdiag | `tests/test_wdiag.sh` (H1), `tests/test_script_e2e.sh` (initial and late descendant at writes 1, 3, 6 and 10, identity change, stacked mount, unreadable table: no probe after the loss) |
| H2 evidence | `POST_0` unset under `set -u`; a previous case's hash reused when `SAFE` failed; `diag` ignored write failures; `@4072` and `@4096` both recorded as "data 5 bytes"; the log window cut at 200 lines | every field of a case is reset at its start and shown as `<not taken>` when absent; the record keeps the whole window; sizes are effective bytes (`@N`, `@N:C`, literal bytes not characters); the DIAG record must have exactly the calls the arguments imply (open, write/pwrite with `want` = bytes asked and `off` = offset asked, fstat, optional fsync, close), well-formed, and agree with the RESULT line, else the case is **INCONCLUSIVE**, the body stops, and `evidence=INCOMPLETE` is recorded. The probe refuses to start if `E9P_PROBE_DIAG` cannot be appended to (exit 2, nothing attempted) and exits 4 if a DIAG line fails later. A record file that cannot be written is also inconclusive | `tests/test_wdiag.sh` (H2) |
| H3 controls and correlation | a wrapper printing `RESULT ok` passed all four controls; a single forged `T118 Rerror` line gave `protocol=PASS`; preparations were unchecked and unbounded; the second 4072-byte block could equal the first | controls are judged on four sides (`client`, `protocol`, `state`, `evidence`): DIAG shows the write returned every byte and fstat/fsync/close succeeded; the wire shows an open by this probe, then Twrite segments on that fid, on the connection that negotiated, contiguous from the requested offset, within the iounit, each Rwrite with `rcount == count`, total = bytes asked; the file has the expected size and sha256 afterwards, computed independently from the reference. Preparations (`echo 0 > led`, scratch := reference) run under `timeout`, are read back, and each case starts from a verified state; a failed preparation or control stops the body. A refusal is accepted only if the first segment was answered `Rerror` with the exact text, on the fid this probe opened, at the offset asked. Fragmentation (4072 + 24) and fid-number reuse are handled (a fid counts only between its open and clunk inside the window); tags are not assumed unique. `protocol=PASS` means the server built that reply; it is not proof that the process received it, which is the `client` verdict | `tests/test_wdiag.sh` (H3: 30 hand-made windows, noop, nodiag, forged, zero-byte) |
| H4 configuration | the documented command used 8192/8192 and four connections; `msize_check` only counted a failure | see "Fixed parameters" above; `msize_check` plus the exact 8192 -> 4096 pair and the server banner (`conns=1 waiting=1`) gate the body | `tests/test_wdiag.sh` (H4 tables), `tests/test_script_e2e.sh` |
| H5 portability | `wseq` with 4294967296 on a 32-bit `off_t` wrote at offset 0 and logged 4294967296; legacy `pwrite` ignored an isolated `close` error | offsets and lengths are validated (`ERANGE`, sign, `off_t` representability, offset + length) before the file is opened; the `off` in DIAG is the `off_t` value used; `pwrite` now reports an isolated close error like `open` and `wseq` | `tests/test_wdiag.sh` (H5; runs the 32-bit build when `cc -m32` works) |

Limits that remain. The path checks (identity, descendants) have an unavoidable
gap between the query and the use, so the bench must be exclusive; the oracle
makes the gap as short as it can. The `fsync` pairs are not repeated in reverse
order: the instrument records which call carried the error and does not infer
causality from the order. The fake-kernel tests prove the instrument's logic;
they say nothing about the kernel.

## Interactive procedure for 00i

**Blocked until 005 releases an exact SHA and 00i authorizes that SHA and these
operations.** Same preconditions and privileged-command allow-list as in the audit
M002-H ("Roteiro interativo de 00i"), with these changes after M002-I: the three
parameters are enforced, so the command below is the only one that starts; a run
stops by itself (ABORT or INCONCLUSIVE) at the first loss of trust, structural
failure or incomplete record, so the operator's Ctrl-C is a fallback, not the
safeguard.

Preconditions (stop on any failure): local trusted interactive terminal, ordinary
user, clean source tree at the released SHA, no other 9p client, automounter or
writer, `/mnt/e9p` absent or empty and not a mount point, port 5640 free, a second
terminal available, enough disk space.

```bash
set -eo pipefail
test "$(id -u)" != 0; test -t 0
read -r -p 'SHA released by 005 and 00i: ' sha
[[ $sha =~ ^[0-9a-f]{40}$ ]]; test "$(git rev-parse HEAD)" = "$sha"
test -z "$(git status --porcelain)"
D=$(mktemp -d /tmp/wdiag.XXXXXXXX); echo "$D"
env -i HOME="$HOME" PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin LANG=C.UTF-8 \
  make BUILD="$D/check" SAN=1 test 2>&1 | tee "$D/check.log"     # includes tests/test_wdiag.sh
set +e
env -i HOME="$HOME" USER="$(id -un)" PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin LANG=C.UTF-8 \
  OUT="$D/run" PORT=5640 MNT=/mnt/e9p MSIZE=8192 EXPECT_NEGOTIATED=4096 \
  SERVER_ARGS='--msize 4096 --conns 1 --waiting 1' \
  tests/mount_smoke.sh -p wdiag 2>&1 | tee "$D/console.log"
printf 'script=%s tee=%s\n' "${PIPESTATUS[@]}" | tee "$D/exit"
```

Afterwards (no manual cleanup, no repetition): no process of the run, no listener
on 5640, `/mnt/e9p` free and restored, `grep -E 'ABORT|INCONCLUSIVE|WARN|RESIDUE|FAIL|gate passed' "$D/console.log"`,
ten records in `$D/run/diag`, then hash everything. Reading the results:

* `ABORT: phase wdiag: ...` before the body: the configuration is not the
  historical one; nothing was written. Report it, do not retry with other values.
* `INCONCLUSIVE` or `ABORT: trust in the mount was lost`: stop; the evidence up to
  that point is preserved; escalate to 005.
* Every case needs `client`, `protocol`, `state` and `evidence`. A `client=FAIL`
  with `protocol=PASS` and `evidence=OK` is a valid diagnostic outcome (the server
  refused and the process did not see an error): it is the finding, not a defect
  of the run. Cross each record with `$D/run/server.log` (complete).
* No conclusion about the kernel follows from this run alone.

## Not part of this trial

Comparing a single call with Bash/`dd` under tracing (`strace`), a different
kernel or mount options, and reproducing outside this host for the 9p/netfs
maintainers all need their own authorization and review (diagnosis, "Proposta a
005"). Nothing here claims that the kernel is at fault: the diagnosis names it as
the main hypothesis, from static reading of the sources, not from observation.

## Tests that exist now (unprivileged)

M002-I: `tests/test_wdiag.sh` (H1-H5 counterexamples of the audit and their
positive twins; hand-made log windows; 32-bit probe when available),
`tests/fake_kernel_probe.sh` (test double used by `tests/test_script_e2e.sh` to run
the whole wdiag body without a mount), `tests/errno_probe_closefail.c` (a probe
whose `close` fails). Earlier:

`tests/test_errno_oracle.sh` (verdicts, zero-byte return, SAFE, records without
payload, `wseq` on `/dev/full` and `/dev/null`, usage errors),
`tests/test_tcp.c` (`test_log_correlation`: tag/fid/offset/count present, payload
absent, historical text intact), `tests/test_script_e2e.sh` (phase `wdiag` runs
its lifecycle and, on a plain directory where nothing can be refused, fails every
refusal case with three separate verdicts and ten records).

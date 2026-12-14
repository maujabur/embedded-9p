# Historical experiment results

These files were produced by earlier revisions of the scripts and are kept as
recorded. They are evidence of what was observed then, not re-derived values.

* `functional-esp-profile.txt` (git 48d7300): the mount was requested with
  `msize=8192`, the server was limited to 4096 and the kernel's mount line
  shows `msize=4096`, so the NEGOTIATED value was 4096. Lines 61 and 63 print
  "(msize=8192)" because the script then labelled the measurement with the
  client's REQUESTED value. Read them as: requested 8192, server maximum 4096,
  negotiated 4096. The frame counts there belong to the negotiated 4096 profile.
  Nothing in the file was edited.
* The "PASS" counts in the `functional-*.txt` files come from the earlier
  "expected denial" check, which accepted any failure. The error messages they
  record (for example `Permission denied`, `Input/output error`) remain valid
  observations; the pass count is not an errno-verified count.
* No negotiated msize is claimed for any run that did not record it.

Runs made after M002-C record all msize values per run (`lib_msize.sh`).

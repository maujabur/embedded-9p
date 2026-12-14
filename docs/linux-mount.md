# Linux v9fs mount: procedure and results (issue #2)

Everything here was run on one machine and one kernel. Numbers marked
**M** were measured by the scripts in `tests/`; raw output is in
[results/](results/). Anything else is labelled as inference or unmeasured.

| Item | Value |
|---|---|
| Host | `book4`, Intel Core i3-1315U, Debian 13 |
| Kernel | `Linux 6.12.113+deb13-amd64 #1 SMP PREEMPT_DYNAMIC Debian 6.12.113-1 (2026-10-15)` |
| 9p support | modules `9p`, `9pnet`, `9pnet_fd` (`CONFIG_9P_FS=m`, `CONFIG_NET_9P_FD=m`) |
| Server | `build/plain/e9p_synth_server`, `127.0.0.1:5640`, `-O2` |
| Code under test | `48d7300` for sections 1 to 7; later commits for section 8 and the 64-fid rows (see git log) |
| Tools | `gcc 14.2.0`, `clang 19.1.7`, `gcc-multilib 14.2.0`, `arm-none-eabi-gcc 14.2.1`, `tc`/`ip` from iproute2 |

## Mount options used

```text
trans=tcp,port=5640,version=9p2000,cache=none,msize=4096   (or msize=8192)
```

The kernel reports (`/proc/mounts`):

```text
127.0.0.1 /mnt/e9p 9p rw,relatime,access=any,msize=4096,trans=tcp,noextend,port=5640 0 0
```

`access=user` was also requested once. The kernel still reported
`access=any` and sent one `Tattach` per mount (**M**,
`results/functional-access-user.txt`). With plain `9p2000` there is no uid
translation to do. The per-uid attach worry in review item C4 did not
materialise on this kernel.

## Reproducible procedure

Tools: `gcc`, `make`, `python3`, `bc`, `ss`, `sudo`, `timeout`; `shellcheck`
is optional. No other packages were installed.

```sh
# 1. unit and transport tests (no root needed)
make clean && make SAN=1 test

# 2. run the server by hand (terminal 1); -v logs every request/reply type
make BUILD=build/plain CFLAGS="-O2 -g" server
build/plain/e9p_synth_server --bind 127.0.0.1 --port 5640 --msize 4096 \
    --fids 32 --conns 1 --waiting 1 --grace-ms 3000 -v

# 3. mount (terminal 2); needs root
sudo modprobe 9pnet_fd && sudo modprobe 9p
sudo mkdir -p /mnt/e9p
sudo mount -t 9p 127.0.0.1 /mnt/e9p \
     -o trans=tcp,port=5640,version=9p2000,cache=none,msize=4096
ls -l /mnt/e9p; cat /mnt/e9p/version

# 4. unmount: normal first
sudo umount /mnt/e9p
# only if the server is gone and umount hangs:  sudo umount -f -l /mnt/e9p
```

Automated runs (each refuses to start if `/mnt/e9p` is a mount point or is not
empty, or if port 5640 is taken; each unmounts and stops the server on exit,
normal `umount` first):

```sh
tests/mount_smoke.sh                       # functional phase, msize 8192
MSIZE=4096 tests/mount_smoke.sh            # msize 4096
MSIZE=8192 SERVER_ARGS="--msize 4096 --conns 1 --waiting 1" tests/mount_smoke.sh
                                           # ESP32 candidate profile
MSIZE=4096 tests/mount_smoke.sh -p recovery   # kill/freeze/restart the server
tests/mount_admission.sh                   # second mount vs. --conns 1
MSIZE=4096 SERVER_ARGS="--msize 4096 --conns 1 --waiting 1" tests/mount_smoke.sh -p length
                                           # reported sizes, append, tail -f, cp (section 8)
tests/netns_silent_loss.sh                 # silent loss, about 40 min: sudo ip netns / tc (section 9)
S2_UT="15000 5000" tests/netns_silent_loss.sh -s "S1 S2 S3 S4 S5"   # short cases, about 8 min
```

Since M002 the scripts also record the full commit SHA, tool versions, the
three msize values (client requested, server maximum, negotiated) and the
effective mount options, and their negative tests assert the intended errno
with server-side evidence (`tests/lib_errno_oracle.sh`, unit-tested without
privileges by `tests/test_errno_oracle.sh`). The measured results below were
produced by the earlier scripts, whose "expected denial" check accepted any
failure; their recorded error messages remain valid evidence, their pass counts
are not re-derived. The post-M001/M002 mount procedure (not yet executed) is in
[linux-mount-m002.md](linux-mount-m002.md).

Every write test runs only after `require_mounted` confirms a 9p mount, so a
failed mount can never write into the plain directory underneath.

## Results

| Run | Result (**M**) |
|---|---|
| functional, client msize 8192 | 66 passed, 0 failed |
| functional, client msize 4096 | 66 passed, 0 failed |
| functional, ESP profile: server `--msize 4096 --conns 1`, client asks 8192, kernel negotiates 4096 | 66 passed, 0 failed |
| functional, `-o access=user` | 66 passed, 0 failed |
| recovery phase | 10 passed, 0 failed |
| admission (second mount, `--conns 1`) | second mount refused after 3036 ms, first mount unaffected |
| `make SAN=1 test` (codec, core, TCP) | 0 failures |
| functional, 64 fids (new default), ESP profile | 66 passed, 0 failed (`results/functional-64fids.txt`) |
| functional, 32 fids (reduced profile) | 66 passed, 0 failed (`results/functional-32fids.txt`) |
| length phase, provider with the callback | 29 passed, 0 failed (`results/length-on.txt`) |
| length phase, `--no-length` (old behaviour) | recorded only, nothing judged (`results/length-off.txt`) |
| recovery phase, repeated after the length/64-fid changes | 10 passed, 0 failed |

The functional phase covers: mount/umount; `ls`, `ls -l`, `ls -la`, `stat`;
`cat` of files whose declared length is 0 (a 1 MiB file with matching md5, also
with `dd bs=512`, `bs=1M` and offset reads); `echo > file`, `>>`, 16 KiB
round trip; `cd`, `..`, `../gpio/..`; permission denials as an ordinary user
and as root; fsync; 300 sequential `cat`, 100 `ls -l`; 8 parallel workers x
100 rounds; 4 parallel 1 MiB reads; 20 mount/umount cycles. The test list is
the script itself.

### 1. FIDs used by the Linux client

| Situation (`cache=none`, 6 files + 1 directory in the tree) | Peak fids (**M**, server `fidpeak`) |
|---|---|
| `ls`, `ls -l`, `stat`, `cat` run one after another | 3 |
| plus 8 parallel workers and 4 parallel readers | 12 |
| 24 files held open at once, table of 32 | 32 (full) |

With a table of 32, the 25th simultaneous `open()` failed with `EMFILE`
(`Too many open files`), and so did reading `status`. The mount stayed healthy
and recovered when the descriptors were closed. Inference, not verified in the
kernel source: the client keeps one fid per cached dentry plus one per open
file, so the budget is about *(distinct paths touched, 8 here) + (files open at
once)*. A second run with 64 fids (the new default, decided by 005) held 56
files open and failed at the 57th, which matches that rule (64 - 8 = 56). The
core costs 16 bytes per fid on 32-bit ARM (docs/memory.md): 64 fids add 512
bytes per connection over the 32-fid reduced profile.

All processes on a mount share **one** TCP connection and one session
(8 parallel workers still gave `conns=01`; **M**). A second connection appears
only with a second mount.

### 2. msize 4096 against 8192

Both mounted and passed every test (**M**). For a 1 MiB read:

| Negotiated msize | Tread frames, `cat` | Tread frames, `dd bs=1M` | Max data per Tread |
|---|---|---|---|
| 8192 | 133 | 130 | 8168 (= msize - 24) |
| 4096 | 261 | 259 | 4072 |

So 4096 roughly doubles the number of round trips per bulk read. Wall time on
loopback was 13 to 34 ms for 1 MiB at either size; that says nothing about
Wi-Fi or lwIP. 4096 is the smallest msize Linux accepts, and the ESP profile
(server limited to 4096, one connection) passed the full list.

### 3. Reads larger than one 9P message

The kernel splits them. `dd bs=1M` and `cat` both received correct data
(md5 equal to the independently generated pattern, four parallel readers
included). A provider read at or beyond the end returns 0, which ended every
`cat`.

### 4. What is a protocol limit, what is v9fs, what was our defect

| Observation | Class | Status |
|---|---|---|
| `echo 1 > led` failed with EPERM. v9fs sends `open(O_TRUNC)` as a `Twstat` with only `length` (+ mtime) set; the core refused all but the blank wstat. 818 `wstat prohibited` replies in the first mount run | **Our defect**; review hypothesis C5 had the wrong mechanism | Fixed in `52e556f`, regression tests in `test_core.c` and `test_tcp.c` |
| `echo more >> scratch` over `hi\n` gives `more\n`: the append lands at offset 0 | v9fs behaviour on a declared length of 0 (`O_APPEND` positions at the client's `i_size`) | Open: needs a provider-reported length (see "Proposals") |
| `tail file`, `tail -n N`, `tail -c N`, `tail -n +N` return the right text | Works: with size 0 the tool reads sequentially | **M** |
| `tail -f` / `-F` print the text, then `file truncated` and the text again on every poll | Declared length 0 (synthetic file) plus no blocking reads. Consistent with `tail` seeing a size smaller than its position; the coreutils source was not read | Not a defect of the core. Real following needs issue #4 (blocking reads) |
| `fsync` on a file succeeds; `fsync` on a directory returns `EINVAL` | File: blank `Twstat`, accepted by design. Directory: returned by the kernel; likely v9fs directories have no fsync operation (source not read) | Not a defect |
| Permission denials | Ordinary user: the kernel checks the mode bits and denies before any message. Root: the kernel allows, the server denies (`permission denied` on `Topen`) | **M**, both paths exercised |
| `touch`, `mkdir`, `rm`, `chmod` fail with EACCES/EPERM | Design: static tree, no create/remove/wstat | As documented in semantics.md |
| 25th concurrent open fails | Fid table size (configuration) | See section 1 |
| `ls` on a stale mount: `EIO` | v9fs behaviour after the connection closed | See section 6 |

### 5. Rejected writes leave the resource unchanged (**M**)

After a state of `led=1`: writes of `11`, `x`, `10`, an empty write and
`1\n\n` were all refused and `cat led` still gave `1`. A write at the end of the
16 KiB `scratch` buffer left its md5 unchanged. A write to a read-only file
left `version` unchanged. In the provider, validation precedes mutation; the
core does not know what a "state" is, so this is a rule for providers
(docs/semantics.md).

### 6. Disconnect, detection time and recovery (recovery phase, **M**)

| Event | What the client did |
|---|---|
| Server killed (`SIGKILL`) while mounted, files open | `ls` and `cat` failed with `EIO` after 6 to 15 ms (kernel got FIN/RST). Plain `umount` worked in 50 to 74 ms. New server + `mount`: worked |
| Server frozen (`SIGSTOP`), connection stays up | A `cat` stayed in state `D` for the whole 8 s window. `SIGTERM` did not remove it. After `SIGCONT` the reply arrived in 7 ms and the mount was usable again |
| Server frozen, then killed | The blocked request failed 5 ms after the kill (`Connection reset by peer`) |
| Client unmounts lazily with fids open | The server saw the close and released the fids (`opens == clunks`) |
| Server stopped with `SIGTERM` with a fid open | `after shutdown: opens=3 clunks=3`: sessions are reset on shutdown |

Consequences:

* The client has **no timeout** for a silent server. Only a closed or reset
  connection ends a request. A device that hangs without closing the socket
  blocks every process using the mount in uninterruptible sleep. This is the
  most important operational finding for the ESP32.
* There is no reconnection inside a mount. The next connection is always a new
  `Tversion` (as transport.md predicted).
* Recovery procedure that worked in every case: stop the users of the mount,
  `sudo umount /mnt/e9p` (50 to 74 ms when the peer is dead); if it hangs,
  `sudo umount -f -l /mnt/e9p`; start or reset the server; mount again.

**Not measured:** how long the *server* takes to notice a client that vanishes
without a FIN or RST (cable pulled, host power loss). Keepalive is configured
(idle 30 s, interval 5 s, count 3, about 45 s by calculation) but no packet
loss was injected, because that needs root-level network changes (an
isolated network namespace with `tc netem loss 100%`, which has not been
requested). The same applies to the client side of a silent network loss.

### 7. Admission with the real client (**M**)

With `--conns 1 --waiting 1 --grace-ms 3000`: the first mount worked; a second
mount's connection was held, then closed after the grace period, so `mount`
failed with `Connection reset by peer` after 3036 ms; the first mount kept
working (`results/admission-server.log`).

## 8. Reported length (P1) against append, truncate, tail, tail -f, cp

Same server, same kernel, same commands, with and without the provider's
`length` callback (`--no-length`). **M**, kernel 6.12.113, msize 4096.

| Command on the mount | Without the callback (declared size 0) | With the callback |
|---|---|---|
| `stat -c %s version` / `ls -l` | 0 | 20 (correct) |
| `printf 'hi\n' > scratch; echo more >> scratch` | `more` (append at offset 0, `hi` lost) | `hi`, `more` |
| 11 appends | 1 line | 12 lines |
| `truncate -s 3` of `abcdef`, then `stat` | content `abc`, size 0 | content `abc`, size 3 |
| `truncate -s 6` | zero-filled to 6 | zero-filled to 6 |
| `tail -n 2`, `tail -c 4`, `tail -n +3` | correct | correct |
| `tail -f scratch` while 5 lines are appended through the mount | prints the text, then `file truncated` and the whole file again on every poll | `start`, `add1`..`add5`, each once, no warnings |
| `tail -f` on `button` while SIGUSR1 toggles it 3 times | `0`, `file truncated`, `0` | `0` and nothing more |
| `tail -f status` (changing text of constant width) | repeats with `file truncated` | one line, nothing more |
| `cat button` after a toggle | new value at once | new value at once |
| `cp` of `pattern` (1 MiB), `version`, `status`; `dd` | n/a | md5 / content correct |
| `mmap` of `version` | `cannot mmap an empty file` | readable (`b'embed'`) |

Reading of the result:

* **Finite content** (`scratch`, `version`, `pattern`): the real length fixes
  `>>`, `truncate`, `ls -l`, `cp`, `mmap` and `tail -f`. These were failures of
  the synthetic file's declared size, now fixed. Not a protocol limit.
* **Instantaneous state**: the real length does *not* make `tail -f` follow it.
  The value changes but its size does not, and `tail -f` watches the size. A
  fixed width (`led`, `button`, `status`) was chosen precisely so `stat` and
  `read` agree; the price is that `tail -f` is silent. That is a limit of the
  file model plus the absence of blocking reads, not a bug. Following a
  state needs polling with `cat`, or the `events` stream of issue #4.
* The effect on the old behaviour is only in the table's left column; with the
  callback absent the core still reports 0, so providers written earlier work
  unchanged (unit test `test_length`).
* Not tested: a state whose size changes between `stat` and `read` (the rules
  in semantics.md say to avoid it), and writers other than the mounting client.

## 9. Silent network loss (P3), measured with netns + netem

All values **M**, kernel 6.12.113, Linux on both ends (server in one network
namespace, kernel 9p client in another, joined by a veth pair; `tc netem loss
100%` on the veth ends inside the namespaces). Host sysctls unchanged:
`tcp_retries2=15`, `tcp_keepalive_time=7200` (the server sets per-socket
keepalive). msize 4096, `--conns 1`. Script: `tests/netns_silent_loss.sh`, raw
output `results/netns-*.txt`. **These are Linux-to-Linux numbers. They say
nothing about lwIP**, whose TCP has its own retransmission and keepalive
implementation and no `TCP_USER_TIMEOUT`.

How each layer was observed:

* *Transport (TCP)*: `ss -tnoi` snapshots in each namespace show which timer is
  running (`keepalive` vs. retransmission `on`), backoff and unacked data. These
  explain the mechanism; they are not separate timestamps.
* *Application, server*: the time of the transport's `close` log line (epoch
  ms) minus the time of the cut. The transport's `poll()` wakes on the socket
  error, so this is the moment the server *acts*.
* *Application, client*: the time a blocked `cat` returns.
* *Resources*: the server's `fids open`, `opens`, `clunks` counters.
* *Recovery*: what the next request, `umount` and `mount` do.

### Results

| # | Situation | Transport mechanism (ss) | Server detects and closes | Client |
|---|---|---|---|---|
| S1 | Client gone, connection idle (Send-Q 0); keepalive 5,2,3 | keepalive probes | **10.0 to 10.1 s** (3 runs; calc 11 s from the last traffic, about 1 s before the cut) | n/a |
| S1 | same, keepalive 30,5,3 | keepalive probes | **44.5 to 46.1 s** (3 runs; calc 45 s) | n/a |
| S2 | Server's reply never acknowledged (server->client dropped), no `TCP_USER_TIMEOUT` | retransmission, backoff grows; keepalive does not run | **973.6 s** (16.2 min, `tcp_retries2=15`) | request failed (`Connection reset by peer`) about the same time |
| S2 | same, `TCP_USER_TIMEOUT` 15000 ms | retransmission | **15.4 to 15.5 s** (3 runs) | still blocked; failed **10.8 to 10.9 s after the network healed** |
| S2 | same, `TCP_USER_TIMEOUT` 5000 ms | retransmission | **5.45 to 5.65 s** (3 runs) | still blocked; failed **0.9 to 1.0 s after heal** |
| S3 | Both directions lost 10 s with a request in flight, then healed; no keepalive | both sides retransmit | did not close | **completed normally 3.2 s after heal** (2 runs) |
| S3 | same, 60 s | both sides retransmit, RTO about 45 s at heal | did not close | **completed normally 20.0 and 46.6 s after heal** (depends on where the heal falls in the backoff) |
| S4 | Idle mount, 20 s outage, heal | nothing to send | did not close | next request normal, 4 to 16 ms |
| S5 | Server process frozen 60 s (SIGSTOP), keepalive 5,2,3 | the kernel answers keepalive for the frozen process; request sits unread in Recv-Q (26 bytes) | **never** | blocked the whole 60 s; completed 4 to 10 ms after SIGCONT |
| S6 | Both directions lost for good, request in flight, keepalive 5,2,3 | server: keepalive (its Send-Q was 0); client: retransmission | **10.1 s** | **request failed after 959.7 s** (16 min); `ls` then fails too |

Resource release: in every case where the server closed the connection it
reset the session at that moment. In the S1 release run the server printed
`opens=1 clunks=1` *before* shutdown, i.e. the provider's `clunk` had already
run when keepalive fired (`results/netns-S1-release-server.log`). `fids open`
at close was 1 to 2 (attach fid plus a walked fid).

Recovery of the Linux client: once the server has closed, the mount is dead.
The next request fails at once (`Connection reset by peer`, 4 to 15 ms) as
soon as packets flow; `umount` took 53 to 100 ms in every case; `mount` + read
after the network was back took 38 ms (S6). There is no reconnection inside a
mount. If the network never returns, the client waits for its own TCP
(16 min, S6) unless the user unmounts (`umount -f -l` works without the
server).

### What `TCP_USER_TIMEOUT` did, measured

* It is the only setting that shortened the **server's** detection when its own
  data was unacknowledged: 973.6 s -> 15.4 s (15000) -> 5.5 s (5000).
  Keepalive had no effect in that case (S2) because keepalive only runs on an
  idle connection.
* It did **not** shorten the **client's** wait during the outage. The client
  learned of the server's close only when the network came back (its next
  retransmission got an RST): 10.8 s and 0.9 s after heal, matching the
  client's retransmission timer at that moment (10 s and 0.9 s in `ss`).
* It is a trade-off, partly inferred: S3 shows that *without* a user timeout a
  60 s outage with a request in flight healed transparently. With a 15 s user
  timeout the server would have closed during that outage and the mount would
  have needed a remount. That combination (both directions lost, user timeout
  set) was not run; it follows from S2 and S3.
* It cannot detect a frozen server (S5): the peer's kernel keeps ACKing.

### Limitations of this measurement

* Linux TCP on both ends, loopback-speed veth (RTT about 0.3 ms). Retransmission
  timing depends on RTT; over Wi-Fi the numbers will differ.
* 100 % loss only; no partial loss, delay or reordering.
* One request in flight per case; one connection.
* The client-side 959.7 s and the server-side 973.6 s are single runs.
* `results/netns-S2-ut15000-ut5000-a.txt`: its client-side line for 5000 ms
  is invalid (a marker file from the previous case was not removed; fixed in
  the script). Its server-side times are valid.
* The error text the client reported was `Connection reset by peer` in S2 and
  S6; why S6 reports a reset rather than a timeout was not investigated.

## Proposals for 005 (status)

* **P1 (reported length): done**, section 8.
* **P2 (64 fids): done**, section 1; 32 stays available as the reduced profile.
* **P3 (silent loss): measured**, section 9.

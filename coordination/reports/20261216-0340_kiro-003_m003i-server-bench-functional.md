# M003-I report: functional validation on the server bench

- Author: Primo 003 (Kiro CLI). Mission: M003-I (dispatch in chat, with the steering complement and 00i's authorizations of the alternative image and its flash). Branch `mission/m003a`, report only. Nothing integrated to `main`.
- Implementation `2967dd1a48c566282bc28f83dbf0441c6179eb75`, **unchanged**. Firmware `m003d-0`, ESP-IDF 5.5.6. Device ESP32-S3 v0.2, USB serial `68:EE:8F:DA:A8:58`.
- Execution: 2026-12-16 about 03:23 to 03:40 UTC (host clock).
- **Result: functional validation passed on the server bench**, over a different Wi-Fi network than the first image used, including optical confirmation by 00i of two on/off cycles and the final dark state (see the final addendum). Mission closed.
- No credential, network name, address or raw capture is in this report. Addresses are described, not quoted.

## 1. First image (guest network): booted, reachable by no one on the server side

- 00i pressed RESET physically and confirmed the application with Miniterm. I then opened a **receive-only** capture, sending nothing and requesting DTR and RTS True before the open, so the open is a single change of the virtual lines. The open did **not** reset the chip: the firmware uptime continued across it (about 663 s in 00i's terminal, 1144 s in the first capture).
- Periodic diagnostics were stable: `stack_min_free` 3712 of 6144, `heap_free` 259860, `heap_min` 264600, `accepted=0`, `frames=0`, `rx=0`, no timeouts or drops.
- A physical RESET by 00i re-enumerated the USB device and closed my capture (a plain open does not follow the device). The beginning of that boot was lost. I replaced it with a capture that reopens by itself. The replacement still received the stored boot output when it opened.
- From the log: Wi-Fi associated and the board received an IPv4 address in the same /24 as the server's Ethernet interface, with the same gateway.
- Connectivity tests from the server: ARP for that address stayed `FAILED` then `INCOMPLETE`; 13 pings without reply over about 12 s; TCP 5640 gave `No route to host`. The serial log meanwhile showed the board associated and no connection reaching the service (`accepted=0`, `rx=0`).
- This is consistent with client isolation in the guest network between wired and wireless clients. **It is not proven**: I made no change to, and no query of, the network infrastructure, as instructed. I stopped the network investigation there.

## 2. Alternative image

- Built from the same source SHA in a new private directory (mode 700), with the credential file supplied privately by 00i (`sdkconfig.alt.local`, mode 600). Zero warnings. The credential check printed `OK` before and after the build. Effective LED configuration unchanged: GPIO21, GRB, brightness cap 16, minimum interval 20 ms, TX timeout 20 ms. Manifest: `git_commit` the SHA above, `git_dirty=no`, `credentials=present`, `stub=yes`.
- **Authorization token: `722d640ff3c47a248771f3462af9e537eb3792b1787f1805b59a02f5ae9b8312`.** Sizes: bootloader 20464 B, partition table 3072 B, app 741504 B. Partition table hash `7f00b6c0…c820` as before. Credentials appear once each in `app.bin` and zero times in the manifest, the logs, the bootloader and the partition table (counts only).
- The credential helper `~/.e9p-bench/set-wifi-credentials.sh` was run by 00i with `E9P_CRED_FILE` set to a second file.
- **About the network's suitability for unauthenticated 9P:** I could not verify it from here, because I know neither the network nor its clients. 00i stated that the credentials correspond to the intended alternative network, authorized the flash, and said reachability would be checked experimentally. Their authorization is what covers the exposure. I did not receive an explicit statement about who else is on that network. Recorded as an open point, not as a confirmation.

## 3. Flash of the alternative image

- Same procedure as M003-G (audited M003-F step 2): preliminary checks passed; images recomputed against the manifest, 3 of 3 match; port by-id symlink, serial and VID:PID matched; no holder; then **one** `flash.sh --execute`.
- esptool 4.14.0, ESP32-S3 v0.2, MAC as expected, stub, 460800 baud. Erase ranges as before: 0x0–0x4FFF, 0x8000–0x8FFF, 0x10000–0xC5FFF. Written 20464, 3072 and 741504 B, each with the hash of data verified, then `verify_flash`: `digest matched` for the three regions, which are discontiguous (no claim about the gaps or the erased margins). Exit codes 0. No full erase, no retry, no baud change.

## 4. Boot, network and service (observed in the serial log)

After the flash the board ran the new image by itself: the capture I opened afterwards showed diagnostics at 74 s and 134 s of uptime, and a `segment` line of the second-stage loader in the stored output. It printed nothing new for about a minute, so I asked 00i for a RESET before I knew that. 00i pressed it. The stored output after that reset contains:

- `phy_init: Saving new calibration data due to checksum fa…` (`I` level; the capture truncated the rest of the line). I did not erase NVS and did not investigate this line. I read it as a stale or absent calibration record, which is plausible for a flash that held another image, but I have not checked it;
- `sta ip` with address, mask 255.255.255.0 and gateway, then `got IPv4`, at 3.0 s of uptime;
- `WS2812 on GPIO21 (reference, unverified on this unit), cap 16, min interval 20 ms, timeout 20 ms; pin untouched until the first request` and `LED port: onboard WS2812 via RMT`;
- `listening on tcp/5640: msize 4096, 64 fids, 1 active + 1 waiting`.

The board got the same address as on the first network, in the server's /24. I do not know why, and did not investigate.

No `E (` error line, no warning, no `ISOLATED` and no late-completion line anywhere in the captures of the first and the second image.

## 5. Connectivity from the server, and protocol

| Step | Result |
|---|---|
| route to the address | direct on the Ethernet interface |
| ping, 4 packets | 4 of 4, 10.7 to 12.6 ms |
| ARP | resolved, MAC matches the device |
| TCP 5640 | connected |
| `smoke9p.sh` board profile, independent bash client, read-only | **182/182 checks passed** (version, attach, walk, open, read, stat, clunk, status and gpio reads, four negative cases) |
| audit Python client, read only | exit 0: version `embedded-9p esp32 m003d-0`, `protocol=9P2000 msize=4096 fids=64`, `sdk=ESP-IDF v5.5.6`; status 96 bytes, `led_req/led_app/led_cnf` all `?`, `out=U`, `btn=?`, `wr_ok/wr_bad/ap_rej` all 0 |

The audit client script has SHA-256 `c45d6537…8e47`, equal to the value in the audited procedure. This confirms what M003-E only showed by inspection: the firmware version and the status format match the client.

The serial log also showed my probes arriving: each connection was admitted, established in 6 to 7 ms, and closed with its fids and peak counts. `accepted=3`, `rejected=0`, `timeouts=0` and `drops=0` at the last diagnostic. Heap and stack stayed stable: `stack_min_free` 3472 of 6144 at the lowest point during the smoke run, `heap_free` about 259000.

My first TCP check was a bare `/dev/tcp` connect and close, which shows in the count as a connection with no frames.

## 6. LED cycle (RMT transmission and physical confirmation)

One run of the audit client with `--ciclo`, with 00i at the bench, about 03:39:41 to 03:39:45 UTC:

| Moment | Observation (from status and file reads) |
|---|---|
| before | `led_req=? led_app=? out=U`, all counters 0 |
| after write 1 | `led_req=1 led_app=? out=P`, `wr_ok=1`; one second later `led_req=1 led_app=1 out=U`, `gpio/led` `?` |
| three seconds later | unchanged: requested 1, applied 1, `out=U` |
| after write 0 | `led_req=0 led_app=1 out=P`, `wr_ok=2`; then `led_req=0 led_app=0 out=U` |
| end | `wr_ok=2`, `wr_bad=0`, `ap_rej=0`, `gpio/led` `?` |

**Observed here:** both writes were accepted, each ended in a completed RMT transmission (`P` then `U`), `led_applied` followed the request, and the output was never isolated. No refusal, no bad write.

**Not established by this software evidence:** that light came out. Optical confirmation is **00i's report**, which I have not received at the time of writing. I add it as an addendum when 00i sends it. Equal white channels at 16/255 cannot distinguish GRB from RGB order, as the earlier reports say. `gpio/led` stays `?` by design.

## 7. What is observed and what is only expected

| Item | State |
|---|---|
| Flash write and verify, alternative image | observed (esptool output) |
| Boot, NVS, Wi-Fi association, IPv4, listener, LED port message | observed in the serial log |
| Server to board: ARP, ICMP, TCP | observed |
| 9P2000 protocol, 182/182, version and status | observed |
| RMT transmission completion and isolation state | observed in status (`P`, then `U`, `ap_rej=0`) |
| Light emission, pin, colour order | **not established; awaiting 00i's report** |
| Isolation of the guest network as the cause of the first failure | consistent with the evidence, not proven |
| Long-term stability, Wi-Fi loss and return, watchdog, B02 | not tested |
| Linux v9fs mount against this board | not run in this mission |

## 8. Residual risks and housekeeping

- The board is powered and serves **plain, unauthenticated 9P with write access** on the alternative network. Its clients are unknown to me (section 2). Power it down or stop the service when the test ends.
- The credential in the image should be rotated after the bench session. `~/.e9p-bench/builds/` and the two credential files stay private and must not be copied.
- The first image (guest network) is no longer on the board. Its build directory stays in `~/.e9p-bench/builds/` and also contains a credential.
- During the run I changed one practice: the receive-only capture I used first did not reopen after a USB re-enumeration. The replacement script is in `~/.e9p-bench/` (outside the repository). The earlier M003-H1 failure, where the monitor ended in ROM download mode, was not reproduced by this capture, which never resets or toggles the lines after opening. I did not run `esp_idf_monitor`.
- The directory permissions of my first capture folder (mode 664 files holding a private address and no credential) were tightened to 600 afterwards.

## 9. Evidence kept (private, not in the repository)

`~/.e9p-bench/m003i.qs1v9iad/` (serial captures of both images, `smoke.log`, `read.log`, `cycle.log`) and `~/.e9p-bench/m003i-flash.vyn6OyUI/` (flash dry run and run logs). No credential appears in them (counts, 0). They contain the board's private IPv4 address.

## 10. Interface changes, CI, tests

No code, configuration source or documentation changed. CI for this report's commit: not checked. Tests run on the device: the ones above. No host test suite (implementation unchanged).

## Next action

Record 00i's optical observation; then wait for 005. A Linux v9fs mount of the board, the 5640 exposure decision and credential rotation need their own releases.

## Addendum: optical observation by 00i (2026-12-16, after the cycle)

00i, at the bench, reported in chat that the onboard LED stayed lit for a period during the 03:39:41 UTC cycle. This is the owner's visual report, not a measurement.

- It supports physical emission through GPIO21 with the frozen configuration, on the server bench, for the ON command.
- The report did not state the colour or the brightness, and did not explicitly confirm that the LED went dark after the OFF command. "Lit for a period" implies it ended, but I record the darkness as not separately confirmed, as in the Book4 report.
- Equal white channels cannot distinguish GRB from RGB order. `gpio/led` stays `?` by design.

Section 7 row "Light emission, pin, colour order": light emission through the pin observed by 00i; colour order and explicit final darkness not established.

## Final addendum: closing optical cycle (2026-12-16 03:45 UTC)

Requested by coordination: LED on for five seconds, off for five seconds, repeated once, left off, with 00i warned beforehand. 00i confirmed readiness, then ran at the bench. I used a private copy of the audit client (`~/.e9p-bench/m003i-cycle.py`, derived from `m003d-led.py` SHA `c45d6537…`, not in the repository) that sends four writes with five-second waits, re-reads the state after each wait and tries to send OFF if anything fails after an ON. Its logic was tested first against the loopback host server, which has no pending state, so the `P` path ran only on the board. The script required the board to start at requested 0, applied 0, `out=U`, `wr_ok=2`, no errors.

Observed from the board (UTC, one connection, exit code 0):

| Time | Command | Requested / applied right after | Output | After five seconds |
|---|---|---|---|---|
| 03:45:43.1 | ON | 1 / 0, then 1 / 1 about 55 ms later | `P` then `U` | 1 / 1 |
| 03:45:48.2 | OFF | 0 / 1, then 0 / 0 about 55 ms later | `P` then `U` | 0 / 0 |
| 03:45:53.3 | ON | 1 / 0, then 1 / 1 about 55 ms later | `P` then `U` | 1 / 1 |
| 03:45:58.4 | OFF | 0 / 1, then 0 / 0 about 55 ms later | `P` then `U` | final state 0 / 0 |

`wr_ok` went from 2 to 6, `wr_bad` and `ap_rej` stayed 0, `led_cnf` and `gpio/led` stayed `?`, and the output was never isolated. The separate reads of `gpio/led_requested` and `gpio/led_applied` agreed with the status in every step. No error or warning line was checked on the serial after this cycle, because the capture was closed before it; the 9P replies are the evidence here.

**Optical confirmation by 00i (chat, at the bench):** the LED lit and went dark twice, each state lasting about five seconds, and it stayed dark at the end. This confirms physical emission through the pin, the timing and the final dark state. This is the owner's visual report. Colour order was not a requirement of the mission and was not investigated. The board remained powered and serving plain 9P on the alternative network (section 8 still applies).

Evidence: `~/.e9p-bench/m003i.qs1v9iad/cycle2.log` (private; it holds the board's private address).

**Mission M003-I: closed.** Separate releases are still needed for a Linux v9fs mount of this board, tests of Wi-Fi loss and return, watchdog, soak and B02, the decision about the exposure of port 5640 on the alternative network, and credential rotation and disposal.

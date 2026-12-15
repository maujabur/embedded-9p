# M003-H1 report: boot observation (stopped: the board was in ROM download mode)

- Author: Primo 003 (Kiro CLI). Mission: M003-H1 (dispatch in chat). Procedure: step 3 of the [Codex M003-F review](https://github.com/maujabur/embedded-9p/blob/5eb7285d6b1b9e971a8f5221e428957259696dac/coordination/audits/20261215-2126_codex_m003f-first-flash.md). Branch `mission/m003a`, report only. Nothing integrated to `main`.
- Implementation `2967dd1a48c566282bc28f83dbf0441c6179eb75`, unchanged. Device: ESP32-S3, USB serial `68:EE:8F:DA:A8:58`. Frozen manifest token `9a4a4f3b…ee45`.
- Executed: 2026-12-15, monitor open from about 21:52 to 21:53:37 UTC (host clock). One run, in a persistent tmux session (closed afterwards), clean `env -i` shell, ESP-IDF 5.5.6.
- **Result: no firmware boot was observed.** The monitor's reset left the chip in the ROM serial download mode. Per the mission, I stopped and did not repeat the reset.
- No credential and no raw capture is in this report.

## What ran

1. Re-validation, all passed before the monitor was opened: HEAD equals the implementation SHA, tree clean, manifest hash equals the token, `frozen/` mode 500 and files mode 400, then **recomputed sizes and SHA-256 of the three images against the manifest (3 of 3 match)**; by-id symlink to a character device, udev serial and VID:PID `303a:1001` match, `lsof` found no holder. No `E9P_*` variable in the environment.
2. One command, taken unchanged from the audited step 3:
   `python -m esp_idf_monitor --port "$PORT" --baud 115200 --target esp32s3 --open-port-attempts 1 "$B/e9p_esp32.elf"`, with `tee` to a private log. esp-idf-monitor 1.11.0 (the monitor opens the port and resets the chip on startup unless `--no-reset` is given).
3. After about 60 s with no change in the output, I sent Ctrl-] once, as the procedure says (within 90 s). The monitor exited. No second invocation, no esptool, no other access to the port.

## Observed

The whole capture is 8 non-empty lines. In substance:

- the monitor opened the port at 115200;
- the ROM printed its identification, `rst:0x15 (USB_UART_CHIP_RESET)` and `boot:0x0 (DOWNLOAD(USB/UART0))`;
- then `waiting for download`, and nothing else for the rest of the observation.

No second-stage bootloader line, no application line, no `embedded-9p m003d-0, v5.5.6` line, nothing from NVS, the LED, RMT, Wi-Fi, DHCP or the listener. The output did not change between about 40 s and about 60 s after the open.

After closing the monitor, passively (no serial open, sysfs only): the device is still enumerated as USB `303a:1001`, same by-id name, no process holds the port. Its current mode (download or application) is **not known**. The same USB ID is used by both modes, so enumeration does not distinguish them.

## Not observed (all of the mission objectives except the first two)

| Objective | State |
|---|---|
| Identity and port availability | observed: USB serial and VID:PID as expected |
| Images and manifest | observed: hashes recomputed, 3 of 3 match |
| Boot stability, NVS initialization | **not observed** |
| LED configuration, RMT adapter availability | **not observed** |
| Wi-Fi association, IPv4, TCP 5640 listener | **not observed** |
| IP address of the board | **not obtained** |

Everything in the last five rows remains only what the code is expected to do, as before.

## What this does and does not show

- It shows that the monitor's reset sequence on this board ended in ROM download mode. In that mode the chip waits for a flasher and runs no application, so the firmware did not run in this attempt.
- It does **not** show a fault in the flashed images. M003-G verified the flash content by digest, and the hashes still match the manifest. This observation is about how the chip was started.
- I did not determine why the chip entered download mode. Candidates, none tested: the DTR/RTS sequence of the monitor on the USB-Serial/JTAG interface leaving GPIO0 low at reset; the board state left by the previous `hard_reset` by esptool; a ROM-level condition on this unit. The previous `--after hard_reset` of M003-G was not observed either, so I cannot say that the firmware ever started on this board.
- No claim is made that the flashed firmware boots, or that it fails to.

## Final known state of the device

Powered, connected by USB, enumerated. Last observed state: ROM download mode, `waiting for download`, at the end of the monitor. If it is still there, it runs no application and no Wi-Fi and no 9P service, so there is no network exposure. If a later reset (for example the one esptool does on closing a session, or a power cycle without BOOT held) returned it to the application, the firmware would start Wi-Fi and the plain 9P listener as described in M003-G. I cannot tell which.

## Not done, by instruction

No further reset, no erase, no rewrite, no esptool call, no network change, no ping, scan, TCP client or LED cycle. Closing the monitor is the only action after the failed observation.

## Evidence kept (private)

`~/.e9p-bench/m003g.INCHV21M/` (mode 700; it reuses the helper's directory prefix): `boot.log` (the capture), `dry.log` of the preliminary dry run, `holders`, `holders.err`. All mode 600, not in the repository. The tmux session was closed.

## Options for 005 and 00i (none started)

These each need their own authorization.

1. Monitor again with `--no-reset` after a controlled reset by another route. This avoids the monitor's own DTR/RTS toggle but still needs something to bring the chip out of download mode. `esp_idf_monitor --help` lists `--no-reset`; I did not run it.
2. Leave download mode with an esptool command that issues only the reset and no flash access (a hard reset after a read-only command such as `read_mac`). It opens the port, uploads the stub, and resets the board. A power cycle by a person on site is the alternative with no software access, but nobody is on site.
3. Read the output with a tool that opens the port without touching DTR/RTS, after the board has left download mode, to see the boot from the app side. The first lines of the boot may be lost if the chip starts before the port is open.
4. Ask the Codex to look at the DTR/RTS handling for the USB-Serial/JTAG case in esp-idf-monitor 1.11.0 and esptool 4.14.0 before the next try. I have not analysed it.

## Corrections to the M003-G report

The M003-G report said the flash at 0x0 to 0xC5080 was verified. It verified three discontiguous regions (0x0–0x4FEF, 0x8000–0x8BFF, 0x10000–0xC507F), not the whole address range. The gaps, and the erased margins after each image (16, 1024 and 3968 bytes), were not compared. I added a traceable erratum in the M003-G report itself and corrected that text in the "Final known state" section.

## Interface changes, CI, tests

No code or documentation changed. CI for this report's commit: not checked. Tests run: image hash recomputation and port checks only; no host test suite.

## Next action

Stop and wait for 005 and 00i.

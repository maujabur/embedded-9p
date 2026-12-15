# M003-E report: artifacts and dry run for the first flash

- Author: Primo 003 (Kiro CLI). Mission: M003-E (dispatch by chat). Baseline implementation: `2967dd1a48c566282bc28f83dbf0441c6179eb75` (M003-D, accepted technically by the Codex review at 5cf5458). SDK: ESP-IDF 5.5.6.
- Report time: 2026-12-15 21:05 UTC (host clock). Branch `mission/m003a`, report only. No merge, nothing on `main`.
- Implementation: **not modified.** The build came from a detached, clean worktree at the baseline SHA (`git_dirty=no` in the manifest).
- **Not done, by instruction:** no flash, erase, reset, serial access or network change. `flash.sh` ran only without `--execute`, which does not open the port. Nothing here comes from the device.
- This report holds no SSID, password, build path with a secret, or image content. The images do contain the credentials (see "Confidentiality").

## 1. Credentials procedure

- `~/.e9p-bench/set-wifi-credentials.sh`, run by 00i in a local terminal. It reads SSID and password from `/dev/tty` without echo, asks for the password twice, and writes `~/.e9p-bench/sdkconfig.local` with mode 600 in a directory of mode 700, outside the repository. It never overwrites an existing file. Nothing goes to arguments, environment or output.
- It enforces what the firmware and the build tools accept: SSID 1 to 32 bytes, password 8 to 63 bytes, no `"`, no backslash, no control characters.
- `--check` prints only the mode and the lengths.
- Tested before use with fake values in a temporary directory (deleted): mismatched passwords, short password, quote, empty SSID, no overwrite, mode 600. All invalid cases were refused.
- 00i ran it. I read the file only through `build.sh`, which compares the effective values and prints `OK` or `MISMATCH`.
- The script lives outside the repository and was not committed. It is a project-specific helper in `~/.e9p-bench/`, not a system change.

## 2. Build

- Shell: `env -i` clean, ESP-IDF v5.5.6, esptool 4.14.0, toolchain `xtensa-esp-elf-gcc esp-14.2.0_20260121`.
- Command: `E9P_LOCAL=~/.e9p-bench/sdkconfig.local tools/build.sh 5.5.6 --root ~/.e9p-bench/builds`. New directory, mode 700, own new `sdkconfig`. The check `effective SSID and password match the inputs; credentials present` was `OK` before and after the build, and `sdkconfig` was unchanged by the build.
- Warnings: 0 in the whole `build.log`.
- Effective configuration (read from the build's `sdkconfig`; credentials not shown):

| Item | Value |
|---|---|
| target | esp32s3 |
| flash size | 4MB (mode dio, 80m) |
| PSRAM | not configured |
| LED | enabled, GPIO21, order GRB |
| ON colour before cap | 255/255/255 |
| brightness cap | 16 |
| minimum frame interval | 20 ms |
| TX timeout | 20 ms |
| Wi-Fi | SSID set, password set (values not read here) |

- The ELF links `rmt_transmit` and `e9p_ws2812_apply_poll`, has `on_done` in IRAM, and does not link `rmt_tx_wait_all_done`.
- A configure-only run without credentials, in a separate private directory, was used only to read the configuration before the credentials existed. It is not an artifact.

## 3. Frozen artifacts and manifest

The manifest has exactly the keys `flash.sh` accepts and no credential value. Directory `frozen/` is mode 500, files mode 400. Build directory name: `5.5.6-20261215T210211Z-1223129-12213` under `~/.e9p-bench/builds/` (private, not in the repository).

**Authorization token (SHA-256 of `manifest.txt`): `9a4a4f3ba45a6885298df43f59a8c91351dc06713f80f09a84b0ec5b358dee45`**
Recomputed independently with `sha256sum`: same value.

| Offset | File | Size (B) | SHA-256 |
|---|---|---|---|
| 0x0 | bootloader.bin | 20464 | `c869e6a99b5c9ee1c026539095fb047b7bb93f860b62d42dddef74ddaab720f3` |
| 0x8000 | partition-table.bin | 3072 | `7f00b6c042a89b15b0cac534f82ed988caf29278ff5700b0c511eb1b5bb7c820` |
| 0x10000 | app.bin | 741504 | `dd16b8aee2…` (first 10 hex digits; the full value is in the private manifest, see below) |

Manifest fields: `manifest_version=1`, `project=e9p_esp32`, `chip=esp32s3`, `sdk=5.5.6`, `idf_version=v5.5.6`, `esptool_version=4.14.0` (style underscore), `flash_mode=dio`, `flash_freq=80m`, `flash_size=4MB`, `before_reset=default_reset`, `after_reset=hard_reset`, `baud=460800`, `stub=yes`, `credentials=present`, `git_commit=2967dd1a48c566282bc28f83dbf0441c6179eb75`, `git_dirty=no`, `inputs_sha256=b9edf8fb…b655` (fingerprint of the configuration inputs, prefix only).

Differences from the M003-D credential-free build, expected: the app is 32 bytes larger (the credential strings) and the bootloader hash differs from the M003-D report (`4f529b3c…` there, `c869e6a9…` here) although the source is the same. The Codex review also saw different bootloader and app hashes and did not establish binary reproducibility. I did not investigate the cause (likely build path or time embedded in the image). The frozen manifest is what identifies this build, not the earlier hashes.

## 4. Checks on the frozen build

| Check | Result |
|---|---|
| SSID or password in `manifest.txt`, `build.log`, `configure.log` | 0 occurrences each (counted, not printed) |
| SSID or password in `bootloader.bin`, `partition-table.bin` | 0 |
| SSID or password in `app.bin` | present once each, as designed (`docs/esp32.md` §7) |
| `flash.sh` dry run with the right token | manifest and images verified, commands printed, `dry run: nothing was touched, the port was not opened`, exit 0 |
| `flash.sh` dry run with a wrong token | refused, exit 1 |
| `tools/test_tools.sh` | 53/53 |

## 5. Version and compatibility with the audit Python client

- Firmware version `m003d-0` comes from `PROJECT_VER` in `CMakeLists.txt`. It is in `app.bin` and `project_description.json`. The unchanged code builds the `version` file as `embedded-9p esp32 m003d-0`, `protocol=9P2000 msize=4096 fids=64`, `sdk=ESP-IDF v5.5.6`, with `msize` and `fids` taken from the effective `CONFIG_E9P_MSIZE_MAX=4096` and `CONFIG_E9P_MAX_FIDS=64`. The ESP-IDF version string in the image is `v5.5.6` (no `-dirty` suffix).
- `20261215-0254_codex_m003d-led.py` (audit branch `audit/m003d-codex`, 5cf5458) compares `version` to exactly those three lines for the device (`m003d-0`, `ESP-IDF v5.5.6`) and checks the 96-byte status with `out=`. **They match by inspection of the code, the configuration and the strings in the image.** I did not run the client, since it needs a device, and the device value comes from firmware I have not booted. The 96-byte status format is the one M003-D's tests cover, and this build adds no code change.
- The earlier note that 005 should update the client's expected version is therefore not needed: the client already expects `m003d-0`.

## 6. Commands for future authorization (not executed)

Run in a clean shell with ESP-IDF 5.5.6 active (`env -i HOME="$HOME" USER="$USER" PATH=/usr/local/bin:/usr/bin:/bin LANG=C.UTF-8 bash --noprofile --norc`, then `. ~/.espressif/tools/activate_idf_v5.5.6.sh`), from `embedded-9p-m003e/embedded/esp32`.

```sh
S=68:EE:8F:DA:A8:58
PORT=/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_${S}-if00
B=$HOME/.e9p-bench/builds/5.5.6-20261215T210211Z-1223129-12213
T=9a4a4f3ba45a6885298df43f59a8c91351dc06713f80f09a84b0ec5b358dee45

# dry run (already done; repeatable, touches nothing)
tools/flash.sh --manifest "$B/frozen/manifest.txt" --authorize "$T" --port "$PORT" --expect-serial "$S"

# real run: ONLY with 00i's written release for token $T
tools/flash.sh --manifest "$B/frozen/manifest.txt" --authorize "$T" --port "$PORT" --expect-serial "$S" --execute
```

`--execute` runs these two commands, in this order (printed by the dry run, paths shortened to `$B`):

```sh
python -m esptool --chip esp32s3 -p $PORT -b 460800 --before default_reset --after hard_reset write_flash \
  --flash_mode dio --flash_freq 80m --flash_size 4MB \
  0x0 $B/frozen/bootloader.bin 0x8000 $B/frozen/partition-table.bin 0x10000 $B/frozen/app.bin
python -m esptool --chip esp32s3 -p $PORT -b 460800 --before default_reset --after hard_reset verify_flash \
  0x0 $B/frozen/bootloader.bin 0x8000 $B/frozen/partition-table.bin 0x10000 $B/frozen/app.bin
```

No erase command exists on this path. Before `--execute`, `flash.sh` also checks that the port is a by-id symlink whose name contains the serial, that it is a character device, and that no other process holds it.

Verification after the write is the `verify_flash` above (reads back and compares). Separate gates, each needing its own release from 00i:
1. Monitor and reset (read-only capture, private): `idf.py -B "$B" -p "$PORT" monitor` (leave with Ctrl-]). Expect `embedded-9p m003d-0, v5.5.6`, the plain-9P warning, `LED port: onboard WS2812 via RMT`, then `got IPv4 ...` and `listening on tcp/5640`. The capture is private: the SDK gives no proof that every line is free of the SSID.
2. First photon, from the audit review: with the board's IP, `python3 20261215-0254_codex_m003d-led.py "$IP_PLACA"` (read only; require `?/?/?`, `out=U`, zero counters), then once `... --ciclo`, with 00i watching the LED.

## 7. Confidentiality and residual risks

- `app.bin` holds the credentials; `~/.e9p-bench/builds/` and `~/.e9p-bench/sdkconfig.local` must stay private. Nothing from them was copied, uploaded or attached. Rotate the credential after the bench session and delete the build directory (`rm -rf` of that one directory) when done.
- The token and the bootloader and partition hashes are published because 00i needs them to authorize. The token is a hash over the manifest, which contains the app hash, and the app hash depends on the password. Guessing a password from it would require a bit-identical rebuild of the image per guess, which the non-reproducible hashes above make impractical. I judge the risk low, but did not prove it. The full app hash is therefore kept in the private manifest only. If 00i prefers not to publish the token either, remove it from this report and give it to 00i privately.

## 8. Open items before `--execute` (for 005 and 00i)

1. 00i's written release naming token `9a4a4f3b…ee45`, and the gate for monitor/reset and for network connection.
2. `stub=yes` is recorded in the manifest, so esptool downloads its loader into RAM and writes at 460800 baud. The earlier identification used the ROM loader without the stub. A ROM-only write needs a different frozen manifest (`E9P_STUB=no`) and a new token. Decide whether the stub is acceptable.
3. What the existing flash content may be overwritten is not stated in the mission (`docs/esp32.md` §10, gate 2). The write replaces 0x0 to the end of the app (about 0xC5000) and does not erase the rest.
4. Pinout of GPIO21 and the WS2812 on the unit are still unverified until the physical run; the code refuses unsafe pins.
5. CI for this report's commit: not checked here. The GitHub CLI authentication was reported ready, but I did not query it.

## Tests actually run

| Run | Result |
|---|---|
| `tools/test_tools.sh` | 53/53 |
| `build.sh 5.5.6` with credentials | success, 0 warnings, config check OK twice |
| manifest, image and token verification | by `flash.sh` dry run and independent `sha256sum` |
| credential leak counts | 0 in manifest and logs and credential-free images |
| wrong token | refused |
| credential helper with fake values | all cases as above |

Not run: any host test suite (the implementation did not change), the Python client, anything on the device.

## Next action

Stop and wait for 005 and 00i.

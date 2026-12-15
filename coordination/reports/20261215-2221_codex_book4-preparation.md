# Second local bench • preparation only

2026-12-15 22:21 UTC • Codex, local bench • owner dispatch for Book4, parallel to M003-H2. Approved implementation 2967dd1a48c566282bc28f83dbf0441c6179eb75 (m003d-0). Report-only branch. No changes to code, interfaces, main or the server. The build used a separate clean detached worktree. The original checkout was preserved.

## Evidence

- USB metadata matched the owner-provided by-id, interface 00 and 303a:1001. The user has read/write access. The device node also permits other local users to open it. No holder was visible to unprivileged fuser or lsof at inspection time. This is neither a lock nor proof of ROM state. The owner reported manual download entry and prior TinyUSB HID firmware.
- ESP-IDF v5.5.6 at 880a203ae603d08a94d06aa01e0d6761958e5e9e activated successfully. Python 3.13.5, esptool 4.14.0, pyserial 3.5, esp-idf-monitor 1.11.0, Xtensa GCC 14.2.0 esp-14.2.0_20260121, CMake 3.31.6 with Unix Makefiles. No installation required. An alternative v6.1.1 checkout is outside the build wrapper's accepted versions.
- From embedded/esp32, used tools/build.sh 5.5.6 with IDF_COMPONENT_MANAGER=0, E9P_LOCAL pointing to an absent file and --root outside the worktree. Effective empty credentials verified before and after build. Automatic freeze completed with git_dirty=no. Rechecked all three hashes, permissions and the flash.sh dry run without --execute. tools/test_tools.sh passed 53/53 synthetic checks. Remote CI pending at handoff.
- No serial opening, control-line activity, monitor, reset, hardware query, device write, erasure, network configuration change, 9P access or privileged operation. No Wi-Fi credentials were requested or used.

| Frozen image | Offset | Bytes | Last image byte inclusive |
|---|---|---:|---|
| Bootloader | 0x0 | 20464 | 0x4fef |
| Partition table | 0x8000 | 3072 | 0x8bff |
| Application | 0x10000 | 741472 | 0xc505f |

The token and files stay private. These are build measurements. No physical bytes verified. The manifest requests DIO, 80 MHz, 4 MB, stub, 460800 baud, default_reset and hard_reset. Both write and verify perform their own reset sequence. PSRAM is disabled. No assumption about installed memory follows from those settings.

## Next release gates

1. Obtain separate approval for local ROM identification including possible control-line transitions. Recheck identity, holders, power, BOOT, prior HID recovery and ownership of flash contents. Confirm S3, MAC, chip revision, JEDEC ID and capacity. Stop on mismatch or protection uncertainty. Treat PSRAM separately. Do not reuse a server authorization.
2. Confirm LED type and wiring before a write. Default WS2812, GPIO21, GRB and brightness cap 16 are configuration choices. Review the three disjoint image ranges, sector margins, existing partition layout and recovery media. Require the exact local manifest digest and explicit release before writing. No full erase. Verify the same frozen bytes. A digest match is not evidence of successful application boot.
3. Separate boot observation from reset experiments. Compare with M003-H2 e68e66edf91f168e50beed5ab1d6a8a6f07fcfa8. Local monitor 1.11.0 serial_reader.py open_serial still changes RTS/DTR with --no-reset. Avoid automatic monitor attachment. Establish manual recovery with the owner, then request one controlled trial per authorization, no retry or automatic transfer to the server.
4. Empty credentials disable Wi-Fi and service startup. For later 9P and optical checks use a separate private build with disposable credentials on an approved isolated network. Do not publish logs, images or secrets. Confirm /version and /status. Distinguish /gpio/led_requested, /gpio/led_applied and independent optical evidence. Without a sensor /gpio/led remains unknown. Linux mounts and erasure require separate decisions.

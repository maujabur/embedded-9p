# embedded-9p

Minimal, bounded 9P2000 server for embedded devices, starting with ESP32 (ESP-IDF).

## Goal

Expose real or simulated device resources as a synthetic file tree mountable by a Linux 9p client, without requiring a disk filesystem.

First proof:

```text
/
├── version         read-only text
├── status          read-only text
├── gpio/
│   ├── led         read/write "0\n" or "1\n"
│   └── button      read-only "0\n" or "1\n"
└── events          blocking read (later milestone)
```

The initial `gpio/*` names are **logical** device resources, not fixed physical pin numbers.

## Architecture

- **Protocol core**: message decode/encode, bounded FID table, tree walk/open/read/write/clunk, error handling. No ESP-IDF calls.
- **Resource provider**: small interface for synthetic nodes; can be backed by simulation, GPIO, RS485, or an application.
- **Transport**: TCP adapter for Linux compatibility; ESP-IDF/lwIP later, POSIX socket harness first.
- **Tests**: host-side byte-level protocol tests, golden vectors, fuzzing, and Linux mount smoke test.
- **Safety**: commands must validate lengths, permissions and values; hardware safety/interlocks remain in firmware.

## Protocol target and compatibility

Start with **9P2000** (not 9P2000.L). Implement the minimum needed for Linux v9fs TCP mounts. Do not assume it interoperates until tested against the actual Linux kernel client. Prefer `cache=none` for changing hardware state.

A prototype mount after a server is implemented:

```sh
sudo mkdir -p /mnt/embedded9p
sudo mount -t 9p 192.168.1.50 /mnt/embedded9p \
  -o trans=tcp,port=564,version=9p2000,cache=none
```

This command is a **target acceptance test**, not a claim that current repository code already supports it.

## Constraints

- Fixed limits for frame length, FIDs, active connections and node count; no unbounded allocations.
- Never trust client lengths, offsets, fid values or paths.
- Explicit semantics for side-effecting writes: validation and acknowledgment do not prove physical execution unless confirmed by the hardware provider.
- Server exposed only on a trusted isolated network until an authenticated, encrypted transport/gateway is designed.
- Avoid conflating process-local Linux mount permission with authentication of 9P traffic.
- Keep MQTT integration optional and strictly above the resource layer.

## Roadmap

See the project issues for protocol groundwork, Linux interoperability, ESP32 port and reliability validation.

## Status
**Linux v9fs mount validated on one kernel (6.12.113) over loopback; no ESP-IDF port, no hardware.** The portable core exists: a bounded 9P2000 wire codec and a session state machine (version, auth refusal, attach, walk, open, read, write, clunk, remove refusal, stat, flush, blank wstat, directory reads) driven by a static resource tree and provider callbacks. It passes golden, malformed-input and random-session fuzz tests under ASan/UBSan.

A POSIX TCP transport (`src/posix/`, `include/e9p/e9p_tcp.h`) and a synthetic resource tree (`examples/`) serve it. `ls`, `cat`, `stat`, writes, `..`, permissions, fsync, concurrent access, remount and recovery were run through the real Linux client: see [linux-mount.md](docs/linux-mount.md) for the procedure, kernel, mount options and measured results.

Not done: blocking reads and event streams (`tail -f` follows finite content that grows, not changing state), reconnection inside a mount (the kernel does not do it), measurement of silent network loss (script written, not run, needs approval), ESP-IDF port, hardware validation. File lengths are reported by an optional provider callback; the synthetic provider uses it. See `docs/` for what is measured, estimated or unverified.

```sh
make test SAN=1    # build and run host tests with ASan + UBSan (includes TCP transport tests)
make server        # build/e9p_synth_server, POSIX TCP server over the synthetic tree
tests/mount_smoke.sh   # real Linux mount test, needs sudo (see docs/linux-mount.md)
```

Documents: [architecture decisions](docs/architecture.md), [critical review](docs/review.md), [survey](docs/survey.md), [interfaces](docs/interfaces.md), [protocol semantics](docs/semantics.md), [transport contract](docs/transport.md), [memory](docs/memory.md), [Linux mount results](docs/linux-mount.md), [ESP-IDF handoff](docs/esp-idf-handoff.md).

License: [MIT](LICENSE).

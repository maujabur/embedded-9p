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
**Early implementation.** The portable 9P2000 wire codec exists with host tests (golden bytes, malformed frames, fuzzing). There is still no protocol state machine, no TCP server, no Linux mount test and no hardware validation.

```sh
make test SAN=1    # build and run host tests with ASan + UBSan
```

Documents: [architecture decisions](docs/architecture.md), [critical review](docs/review.md), [survey of existing implementations](docs/survey.md), [public interfaces](docs/interfaces.md), [memory estimate](docs/memory.md).

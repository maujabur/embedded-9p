# Architecture decisions — initial draft

## AD-001: Minimal 9P2000

Target 9P2000 on TCP for native Linux `v9fs` access. Implement protocol features incrementally: `Tversion/Rversion`, `Tattach/Rattach`, `Twalk/Rwalk`, `Topen/Ropen`, `Tread/Rread`, `Twrite/Rwrite`, `Tclunk/Rclunk`, `Tstat/Rstat`, `Tflush/Rflush`; respond explicitly to unsupported operations. Handle errors using `Rerror`. Valid directory reads and stat structures are part of Linux interoperability, not optional nice-to-haves.

Do **not** promise Linux mount before these paths have been verified against v9fs. The 9P2000 version lacks features offered by 9P2000.L.

## AD-002: Platform-neutral protocol core

C core independent of POSIX and ESP-IDF. Caller supplies framed messages, byte buffers and resource callbacks. Transport boundary owns sockets, framing, timeouts and disconnections. No assumption that lwIP `recv` delivers one entire 9P message.

## AD-003: Bounded resources

Make limits explicit compile-time or init parameters (e.g. 4 KiB max msize, 16 FIDs, one client on an initial ESP32). Never trust these example values as performance measurements. All arithmetic on untrusted lengths must be checked before allocation/copy.

## AD-004: Resource semantics

Model nodes as immutable identities with stable qids; expose metadata and permission rules. A read can return current state; a write can accept a command; an events node may block on a future read after `Tflush` and cancellation behavior are implemented. Avoid pretending that 9P files are regular disk files. No caching for live state by default.

## AD-005: Safety and security

No internet-facing plaintext 9P. Use trusted isolated networks in the first prototype. Document recovery after dropped TCP sessions, stale mounts and unresponsive devices. GPIO safety remains autonomous. `echo 1` must not bypass interlocks.

## AD-006: Dual interfaces

9P may coexist with MQTT, but the resource provider is the source of truth. Publish/subscribe semantics remain MQTT's responsibility; 9P reads are request/response and event streams must be designed deliberately.

## Acceptance sequence

1. Host protocol conformance with deterministic synthetic resources.
2. Linux `mount -t 9p` and read/write/stat/dir listing against host TCP server.
3. ESP-IDF build and native ESP32 TCP server with the same golden vectors.
4. Physical GPIO loopback and repeated reset/disconnect tests.
5. Concurrency, memory, latency and soak measurements; no predeclared performance claims.

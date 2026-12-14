# Memory

Measured values are marked **M** (tool and command given). Everything else is
an **estimate** or a **hypothesis** and says so. The Xtensa code size and
stack frame below were measured with the ESP toolchain found on the bench;
ARM Cortex-M numbers remain as a second 32-bit reference. Runtime figures
(RAM use under lwIP, latency) are still unmeasured. No PSRAM is needed by the core.

## Code size (flash), `-Os`
Re-measured on 2026-12-13 after the `truncate` and `length` additions
(core only; the POSIX transport and synthetic provider are not counted).

| Object | Xtensa ESP32-S3 (GCC 14.2.0) | Cortex-M0+ | Cortex-M4 | x86-64 |
|---|---|---|---|---|
| `e9p_codec.o` text | 3088 B **M** | 2977 B **M** | 3029 B **M** | 4889 B **M** |
| `e9p_core.o` text | 3682 B **M** | 3506 B **M** | 3542 B **M** | 5536 B **M** (+208 B data, relocations) |
| total | about 6.8 KB **M** | about 6.5 KB **M** | about 6.6 KB **M** | about 10.4 KB **M** |

`data` and `bss` are 0 on every target: no global mutable state. The Xtensa
objects were compiled with the toolchain already present on the bench,
`xtensa-esp32s3-elf-gcc` from `esp-14.2.0_20260121` (and `esp-15.2.0_20251204`,
within 16 bytes: 3097 + 3666), `-Os -std=c99 -ffreestanding -Wall -Wextra
-Wconversion -Werror`, no warnings. Only objects were built: no ESP-IDF
project, no linking, no flashing. Commands: `<triplet>-gcc ... -c` and
`<triplet>-size`; `make size` for the host build.

## Structure sizes (bytes)

| Type | 32-bit ARM **M** | x86-64 **M** |
|---|---|---|
| `e9p_session` | 28 | 40 |
| `e9p_fid` | 16 | 16 |
| `e9p_node` (flash) | 16 (20 after M001 `flags`) | 24 (unchanged: fits existing padding) |
| `e9p_provider` (flash) | 28 | 56 |
| `e9p_msg` | 272 | 280 |
| `e9p_stat` | 80 | 112 |

Measured with `nm -S` on a probe object.

## Per connection (RAM)

`M` is the negotiated `msize`. Linux requires `M >= 4096`.

| Component | Bytes | Status |
|---|---|---|
| rx buffer | `M` | design |
| tx buffer | `M` | design |
| session memory | `sizeof(e9p_session) + max_fids x sizeof(e9p_fid)` = `28 + 16 x max_fids` on 32-bit (unchanged by M001; no macro, the caller declares the typed objects): 1052 for 64 fids (recommended), 540 for 32 fids (reduced profile) | computed from measured sizes |
| handler stack | about 1.1 KiB | see below |

Total for `M = 4096`, 64 fids (recommended): 8192 + 1052 = **9244 bytes
(9.0 KiB)** plus the handler stack. Reduced profile, 32 fids: 8192 + 540 =
8732 bytes (8.5 KiB). For `M = 8192`, 64 fids: 17436 bytes (17.0 KiB). The step
from 32 to 64 fids costs 512 bytes per connection (computed, 16 bytes per fid).
Why 64: with a real Linux client, 64 fids allowed 56 files open at once and 32
allowed 24 (measured, docs/linux-mount.md). On x86-64 the host session memory
is 40 + 16 x 64 = 1064 bytes.

### Stack

`e9p_session_handle` has a 912-byte frame on Cortex-M4 **M** (896 on Xtensa
ESP32-S3 **M**, same `-fstack-usage` method; re-measured after the changes)
(`-fstack-usage`; the handlers are inlined, so this includes the two
`e9p_msg` temporaries, 2 x 272 bytes, and a 16-entry qid array). Callee
frames reported by the same tool: `e9p_unpack` 64, `rd_stat` 64, `rd_str`
24, `e9p_pack` 40, `wr_stat` 16, `node_stat` 48, `e9p_stat_pack` 32. A
worst-case call chain adds roughly 150 to 200 bytes, so about **1.1 KiB**
excluding provider callbacks and the transport. That chain figure is an
**estimate** (no whole-program stack analysis was run). A 2 KiB task stack
is a plausible starting point if provider callbacks are small; this is
**unverified** and must be confirmed on the ESP-IDF port.

## Flash for the resource tree

16 bytes per node on a 32-bit target plus its name string. The sample tree in
the README (about 8 nodes) is roughly 130 bytes plus names.

## Observed fid usage

Measured with a real Linux client (kernel 6.12.113, `cache=none`, the
synthetic tree of 12 nodes; docs/linux-mount.md): 3 fids for `ls`/`stat`/`cat`
in sequence, 12 with eight parallel workers, and the 32-entry table filled when
24 files were open at once. The fuzzer's 16 of 16 is not representative.
Inference: about one fid per distinct path touched plus one per open file.

## Not measured

Latency, throughput, lwIP buffers, Xtensa code size, heap use of the
transport. The per-read data limit is `M - 11` bytes (4085 at `M = 4096`);
Linux asks for `M - 24`.

## Effect of choices

- Larger `msize` improves bulk reads at 2 x `M` RAM per connection.
- Each additional connection costs one full per-connection figure.
- A single shared buffer would save `M` bytes but is incompatible with the
  deferred-reply design (a reply may be built while the next request
  arrives), so it is not planned.

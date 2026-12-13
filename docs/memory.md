# Memory estimate

Measured numbers are marked **M**; everything else is an **estimate** to be
replaced by measurements on the ESP-IDF port (issue #3). No PSRAM is needed.

## Measured (host, 2026-12-13)

| Item | Value | How |
|---|---|---|
| Codec code, Cortex-M0+ `-Os` | 2942 bytes text, 0 data, 0 bss **M** | `arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os` |
| Codec code, Cortex-M4 `-Os` | 2994 bytes text **M** | same, `-mcpu=cortex-m4` |
| Codec code, x86-64 `-Os` | 4838 bytes **M** | `make size` |
| `sizeof(e9p_msg)`, 32-bit ARM | 272 bytes **M** | `nm -S` on a probe object |
| `sizeof(e9p_stat)`, 32-bit ARM | 80 bytes **M** | same |

The ESP32-S3 core (Xtensa LX7) is a 32-bit target with the same type sizes,
but no Xtensa compiler was available here, so Xtensa code size is not
measured. The ARM numbers should be treated as the same order of magnitude.

The codec has no static state: 0 bytes of bss/data.

## Per connection (estimate, design in `interfaces.md`)

Let `M` be the negotiated msize. Linux requires `M >= 4096`.

| Component | Bytes | Notes |
|---|---|---|
| rx buffer | M | holds one T-frame; decoded views point into it |
| tx buffer | M | holds one R-frame; reads can fill it in place |
| FID table | about 12 x max_fids | fid, node index, open mode, dir cursor; 32 fids is about 400 bytes |
| Session header | about 32 | state, negotiated msize |
| Deferred requests (#4) | about 16 x max_pending | zero in v1 |
| Handler stack | about 1 KiB | one `e9p_msg` (272) for decode, one for encode, plus a stat (80) and call frames; to be measured |

Total for `M = 4096`, 32 fids, no deferred requests: about **8.6 KiB** of
RAM per connection, dominated by the two buffers. If the handler is strictly
sequential (one request fully answered before the next is read, i.e. until
blocking reads exist) one buffer could be shared, giving about 4.6 KiB;
this is a possible later option and is not assumed.

`lwIP` socket and TCP buffers are outside this figure and are controlled by
the ESP-IDF configuration.

## Throughput bound

One read returns at most `M - 11` bytes of data, and Linux asks for
`M - 24`. At `M = 4096` that is 4072 bytes per round trip. This bounds
bulk transfer; it is irrelevant for LED/button control. No latency or
throughput numbers have been measured.

## What would change these numbers

- Larger msize improves bulk reads at 2 x M RAM.
- More than one connection multiplies the per-connection figure.
- Many dentries per `ls` on a larger tree increase the fid count (review
  item C4).

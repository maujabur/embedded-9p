# Survey of existing 9P implementations

Date: 2026-12-13. Licenses and activity come from the GitHub API and the
repositories' files; code was inspected only where stated. This is a
reuse-feasibility survey, not a quality audit.

| Project | Lang | License | Role | Fit for this core |
|---|---|---|---|---|
| [libixp](https://github.com/0intro/libixp) | C | MIT-style; `intmap.c` under the Plan 9 LPL | 9P2000 client and server library | Server-side design reference. Source not inspected here. Believed to be POSIX/socket-based and to allocate dynamically **[unverified]**; check before ruling it out. |
| [conclusiveeng/lib9p](https://github.com/conclusiveeng/lib9p) (FreeBSD bhyve lineage) | C | BSD-style (file `COPYRIGHT`; GitHub reports NOASSERTION) | 9P2000, .u, .L server | Uses `malloc`, pthreads (`threadpool.c`), hash tables. Good reference for Linux behavior, not reusable on a microcontroller. |
| [bhgv/listyx2](https://github.com/bhgv/listyx2-9p-C-lib-and-plugins) | C | **None found** (no LICENSE; no headers in `libstyx`) | Styx/9P2000 server derived from Inferno libstyx, advertised for ESP8266/ESP32 | About 1.7k lines in `libstyx`, 18 `malloc`-family calls. **Cannot be reused without a license from the author.** Useful only as a reading reference, with no copying. |
| [abbyssoul/libstyxe](https://github.com/abbyssoul/libstyxe) | C++ | Apache-2.0 | 9P2000 parser and writer | C++ and last pushed 2021; not compatible with the C99 constraint. Message tables are a useful cross-check. |
| plan9port `u9fs` and `lib9p` | C | Lucent Public License-style (GitHub: NOASSERTION) | Reference servers on POSIX | Reference for semantics (fid, flush, readdir). Not inspected here; believed to depend on the plan9port libc layer **[unverified]**. |
| Linux `net/9p`, `fs/9p` | C | GPL-2.0 | The *client* we must satisfy | Not reusable (GPL) but the authoritative source for interoperability. Read in this review. |
| diod | C | GPL-2.0 | 9P2000.L server | 9P2000.L only; GPL. Out of scope. |

## Conclusion

No small, permissively licensed, allocation-free, transport-neutral C
implementation of 9P2000 was found. The closest embedded candidate has no
license. Writing the codec is therefore justified; the codec is about 600 lines of
C and the risk is concentrated in semantics (fid lifecycle, directories),
not wire format. libixp and lib9p remain the references to compare behavior
against, and libixp/plan9port clients are candidates for independent
conformance testing (see review item C9).

The survey is not exhaustive: I did not audit Zephyr, NuttX or RIOT trees
for in-tree 9P servers, nor private forks. A reviewer with other leads is
welcome to extend this table.

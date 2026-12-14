# Project status

As of 2026-12-14. Maintainer: 005.

- Baseline audited: e2866fcbd0a876466fcd0915b383d467001b0ff8.
- Core and POSIX transport delivered; Linux interoperability and network-loss experiments reported.
- Independent Codex audit complete: [report](audits/20261214-1224_codex_pre-esp32.md). 3 conditional blockers, 10 recommended corrections, 4 future improvements; static/documentary audit, no rerun of privileged experiments or sanitizers.
- No implementation mission currently dispatched. Primo 003 remains on hold.
- Next: coordination to dispatch core and transport corrections, then review before ESP-IDF integration. Stack measurement belongs to embedded acceptance; physical validation remains subject to 00i authorization.
- No production or untrusted-network approval.

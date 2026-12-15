# M003 — Physical identification release

Executor: Codex. Host: server. Reference implementation bc085ecd3f2f02b0d59da7186eb434a800d19cea. Independent audit 193c5a2432aef0cc7a4e4ccbd0e5b815e6006e57.

00i explicitly authorizes opening serial, entering ROM bootloader, identification without stub and necessary resets of ESP32-S3-Zero serial 68:EE:8F:DA:A8:58. No flash writing or erasure.

Follow pinned docs/esp32.md section 10 and independent audit conditions. Confirm power, console, exclusivity and exact persistent by-id, ESP32-S3, MAC and 4 MB flash. Stop on discrepancy or uncertainty. Existing firmware may start after reset. No monitor, network changes, installation or additional privileges. Publish report separately. Flash release remains separate.

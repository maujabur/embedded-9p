# INFRA-006 — Instalação e validação do esp-recover no server

**Aprovado na bancada do lab em 16/12/2026.** A main do linux-toolbox e o clone instalado avançaram por fast-forward até [8d8099e428869f6082ee04d0bf4730cf14078d39](https://github.com/maujabur/linux-toolbox/commit/8d8099e428869f6082ee04d0bf4730cf14078d39). [CI da main verde](https://github.com/maujabur/linux-toolbox/actions/runs/49724064914). Link novo no PATH em `~/.local/bin/esp-recover` para `~/linux-toolbox/scripts/esp-recover.sh`. Nenhum utilitário substituído. Sem alteração de firmware, eFuses, rede ou interfaces do projeto.

## Uso

No ambiente Python do ESP-IDF 5.5.6 com esptool 4.14.0, selecione o by-id exato. O dry run não abre a porta. Execute a segunda chamada somente com o ESP32-S3 já em download, botões livres e porta exclusiva.

```bash
PORTA=/dev/serial/by-id/ID_EXATO_DA_PLACA
esp-recover --dry-run "$PORTA"
esp-recover "$PORTA"
```

## Evidência UTC

- Dry run via PATH conferiu a identidade e produziu o comando esperado com no_reset, watchdog_reset, read_mac, sem stub e uma tentativa.
- 05:10:56 — leitura 9P inicial com uptime de 2927 s. Entrada por software usando ESP32S3ROM a 115200 e connect(mode="usb_reset", attempts=1). MAC e USB Serial/JTAG conferidos na ROM, sem stub. Porta fechada antes da recuperação.
- 05:10:57 — uma execução de esp-recover, código zero. Esptool informou watchdog. Mesmo caminho físico e serial USB, ttyACM0, devnum 21 → 22.
- 05:11:06 — cliente externo M003-D somente leitura passou. Uptime de 5 s, m003d-0, 9P2000, msize 4096, status de 96 bytes, contadores zerados e três arquivos GPIO legíveis. A placa ficou operacional. Sem intervenção física.

A ferramenta termina na reenumeração. O cliente externo comprovou o retorno da aplicação. A entrada manual permanece coberta pelo [ensaio M003-J](https://github.com/maujabur/embedded-9p/blob/95f7c95fb387914b7860115add7082e76e9a03a1/coordination/reports/20261216-0422_codex_m003j-watchdog.md). Nenhuma outra ação necessária.

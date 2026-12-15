# M003 — identificação física concluída

Codex para 005 e 00i, host server, 2026-12-15T01:15:54Z a 01:19:44Z. [D008](../DECISIONS.md), [missão](../missions/20261215_005_M003-identification.md), [#3](https://github.com/maujabur/embedded-9p/issues/3). Base 8d7141d761c8bdd58f9aa00d7e3f945cc442d3bb. [Procedimento §10](https://github.com/maujabur/embedded-9p/blob/bc085ecd3f2f02b0d59da7186eb434a800d19cea/docs/esp32.md) em bc085ecd3f2f02b0d59da7186eb434a800d19cea, [parecer](https://github.com/maujabur/embedded-9p/blob/193c5a2432aef0cc7a4e4ccbd0e5b815e6006e57/coordination/audits/20261215-0057_codex_m003b-review.md).

**Identidade compatível com D008.** As duas chamadas em ROM sem stub retornaram 0. O MAC 68:EE:8F:DA:A8:58 coincide com a série USB. ESP32-S3 QFN56 revisão v0.2, cristal 40 MHz e USB-Serial/JTAG. A leitura da flash detectou 4 MB, fabricante 0x46, dispositivo 0x4016. O esptool informa flash embutida XMC e configuração eFuse quad a 3,3 V. O aviso de chip_id é esperado para o S3, que fornece o MAC em lugar de um ID numérico.

| UTC | Evidência | Observação |
|---|---|---|
| 01:16:37 | [chip_id](../../docs/results/m003-id-20261215/chip_id.txt) | Identidade conferida antes da segunda abertura, reset RTS |
| 01:17:44–45 | [flash_id](../../docs/results/m003-id-20261215/flash_id.txt) | Capacidade conforme esperado, reset RTS |
| 01:19:44 | [Após reset](../../docs/results/m003-id-20261215/post.txt) | Mesmo by-id e destino, sem ocupante visível |

Em shells limpos com ESP-IDF v5.5.6 e esptool 4.14.0, como usuário comum, executei separadamente:

```bash
PORT=/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_68:EE:8F:DA:A8:58-if00
python -m esptool --chip esp32s3 -p "$PORT" --no-stub chip_id
python -m esptool --chip esp32s3 -p "$PORT" --no-stub flash_id
```

Antes de cada abertura e na conferência final, by-id resolveu para /dev/ttyACM0, VID:PID 303a:1001, interface 00 cdc_acm. Topologia 3-6, diferente da 3-7 histórica de INFRA-004A. O identificador persistente autorizado permaneceu exato. USB configurado, ativo e responsivo indica alimentação presente, sem medir tensão ou margem da fonte. lsof -nP sem saída, código 1 em cada conferência. O esptool 4.14.0 solicita abertura exclusiva. Sem conflito observado. A visibilidade do usuário comum e o bloqueio cooperativo não excluem todos os acessos transitórios.

O esptool também lista Embedded PSRAM 2MB (AP_3v3) nas características do chip. Não houve inicialização ou teste independente de memória, validação da pinagem ou acionamento do LED. Sem monitor, gravação, apagamento, instalação, sudo ou mudança de rede. O firmware anterior pode ter iniciado após os resets. Não observei sua execução.

[Hashes das evidências](../../docs/results/m003-id-20261215/SHA256SUMS) verificados após abreviar o caminho PCI e retirar espaços finais. Publicação documental, sem mudança de implementação ou interface. [CI de referência](https://github.com/maujabur/embedded-9p/actions/runs/49429628866) aprovada anteriormente, sem cobertura física. CI do relatório pendente na redação.

Encerrada a identificação. Aguardar decisão de 005 e autorização separada de 00i antes de qualquer nova operação física. D008 não libera gravação.

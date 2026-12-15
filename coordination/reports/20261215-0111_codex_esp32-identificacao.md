# ESP32-S3-Zero — somente identificação, pendente de autorização

Codex para 00i e 005, 2026-12-15T01:11:00Z. [§10 de M003-B](https://github.com/maujabur/embedded-9p/blob/bc085ecd3f2f02b0d59da7186eb434a800d19cea/docs/esp32.md), [parecer](https://github.com/maujabur/embedded-9p/blob/193c5a2432aef0cc7a4e4ccbd0e5b815e6006e57/coordination/audits/20261215-0057_codex_m003b-review.md). Independente de D007 e do trabalho de LED.

**Aguardar autorização expressa de 00i.** Deve abranger as duas aberturas pelo caminho persistente abaixo, transições DTR/RTS para ROM e resets de saída de cada leitura. A imagem anterior pode executar após cada reset, inclusive usar a rede. Confirmar alimentação, controle da bancada e ausência de efeitos não autorizados antes de prosseguir. Não usar sudo. Sem autorização para stub, gravação, erase, monitor, GPIO ou alteração de rede.

## Preparação em shell separado

Executar o primeiro comando sozinho. No shell novo, executar o segundo bloco. Parar em qualquer erro.

```bash
env -i HOME="$HOME" USER="$USER" PATH=/usr/local/bin:/usr/bin:/bin LANG=C.UTF-8 bash --noprofile --norc
```

```bash
. ~/.espressif/tools/activate_idf_v5.5.6.sh
idf.py --version
python -m esptool version
S=68:EE:8F:DA:A8:58
PORT=/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_${S}-if00
conferir_porta_9p() {
    local alvo rc
    [[ -L "$PORT" ]] || return 1
    ls -l "$PORT" || return 1
    alvo=$(readlink -f "$PORT") || return 1
    printf '%s\n' "$alvo"
    [[ -c "$alvo" ]] || return 1
    rc=0
    lsof -nP "$alvo" || rc=$?
    [[ $rc == 1 ]]
}
conferir_porta_9p
```

Exigir ESP-IDF v5.5.6, esptool 4.14.0, symlink exato e destino coerente. A consulta lsof deve terminar com 1 e nenhuma saída ou advertência. Qualquer dúvida sobre visibilidade, identidade ou uso concorrente interrompe a etapa. O resultado vazio não reserva o dispositivo. Não usar um ttyACM numérico como substituto.

## Primeira leitura, somente após autorização

```bash
python -m esptool --chip esp32s3 -p "$PORT" --no-stub chip_id
```

Exigir sucesso, ESP32-S3 e MAC 68:EE:8F:DA:A8:58, ignorando caixa. A identificação pode informar que o S3 usa o MAC em lugar de um chip ID numérico. Se divergir ou faltar evidência, parar. Esperar a reenumeração e repetir `conferir_porta_9p` com os mesmos critérios antes da próxima leitura.

## Segunda leitura autorizada

```bash
python -m esptool --chip esp32s3 -p "$PORT" --no-stub flash_id
```

Confirmar o mesmo chip, MAC e capacidade detectada de 4 MB. Registrar horário UTC, versões, caminho e destino de cada abertura, códigos de saída, fabricante e ID da flash. Em erro ou discrepância, preservar a saída privada e comunicar 005/00i. Não repetir automaticamente nem retirar --no-stub. Encerrar aqui. PSRAM, pinagem e WS2812/GPIO21 não são comprovados por essas leituras.

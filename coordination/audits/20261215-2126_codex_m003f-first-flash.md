# M003-F — parecer independente e procedimento remoto

Codex para 005 e 00i, 2026-12-15T21:26:00Z · [#3](https://github.com/maujabur/embedded-9p/issues/3) · [M003-E](../reports/20261215-2105_kiro-003_m003e-flash-preparation.md) · [política de bancada](../../docs/esp32.md)

**Artefatos e comandos tecnicamente favoráveis, inclusive stub em RAM. Manter a gravação suspensa até confirmar a segurança da rede e receber liberação explícita.** 00i permite sobrescrever todo o conteúdo anterior sem backup. Isso resolve a preservação dos dados, sem autorizar execução nem acrescentar apagamento integral. Não houve acesso à serial, reset, gravação, reconstrução, alteração da rede ou conexão com a placa nesta revisão.

## Condição de rede anterior à gravação

O reset após write_flash pode iniciar o firmware **antes** de verify_flash. Há outro reset ao terminar a verificação. Em main/main.c, app_main inicializa NVS e Wi-Fi, há reconexão e IP_EVENT_STA_GOT_IP inicia o serviço. O adaptador escuta em INADDR_ANY:5640. O servidor 9P2000 permite escrita em claro, sem autenticação. A aprovação para Wi-Fi e serviço automático tem de anteceder a primeira gravação desta imagem, mesmo que o teste do cliente seja autorizado apenas depois. Fechar o monitor ou a sessão Tailscale não encerra o serviço.

Inspeção passiva no server em 15/12. Ethernet ativa com uma rede privada /24 e rota padrão, Wi-Fi local inativo. Há rotas Tailscale em tabela separada. Não encontrei dados que vinculem a rede de visitantes a uma rota permitida, concessão ou regra de firewall. Tailscale dá acesso de 00i ao server. O TCP partirá do server. A placa não foi identificada como nó da VPN. **Alcance de TCP 5640 indeterminado.** Isolamento entre clientes Wi-Fi pode impedir acesso entre estações, e políticas LAN↔visitantes, VLAN, filtragem de retorno ou isolamento do AP podem impedir Ethernet→placa. Uma rota padrão não confirma encaminhamento nem permissão. Nenhum ping, varredura, associação Wi-Fi, consulta à placa ou mudança de configuração.

Antes de liberar, 00i deve confirmar com o responsável pela rede que somente pares confiáveis poderão alcançar o serviço enquanto a placa estiver ligada, inclusive após reconexão. Conferir política já existente de visitantes, acesso da LAN, isolamento entre estações e ausência de exposição externa. Verificar disponibilidade de 2,4 GHz e DHCP. Planejar encerramento ou contenção por responsável local se necessário. Não desativar isolamento para obter um teste verde. Se não puder atestar segurança, **parar antes de gravar**. Se segurança estiver confirmada mas alcance permanecer incerto, admite-se autorizar gravação e boot, deixando TCP pendente ou limitando a uma tentativa autorizada após identificar o IP. A impossibilidade de conexão sozinha não identifica falha de firmware.

## Proveniência e integridade

- Fonte 2967dd1a48c566282bc28f83dbf0441c6179eb75 em worktree destacado limpo. CMakeCache e project_description apontam para esse projeto. Ponta mission/m003a 1e27fa6e91435cad37fb084f125ceeab13b58407 acrescenta apenas relatórios desde a implementação. SDK local v5.5.6 em 880a203ae603d08a94d06aa01e0d6761958e5e9e, árvore limpa. Identificação do GCC confere com manifesto. [CI da implementação](https://github.com/maujabur/embedded-9p/actions/runs/49448522536) e [CI de E](https://github.com/maujabur/embedded-9p/actions/runs/49647278498) com oito jobs verdes cada. [Relatório D](https://github.com/maujabur/embedded-9p/actions/runs/49449637507) também verde. A CI cobre host, mutações e Cortex-M, sem validar o hardware nem autenticar a origem do binário privado.
- Recalculei SHA-256 do manifesto e comparei os 64 hexadecimais com o token M003-E fornecido por 00i. Conferi 19 chaves e três entradas, projeto e9p_esp32, esp32s3, Git limpo, SDK, ferramentas, resets e parâmetros. Recompus inputs_sha256 de sdkconfig.defaults e sdkconfig.local conforme CMakeLists e comparei com marcador e manifesto. Recalculei tamanhos e SHA-256 de cada imagem, comparei bytes com originais indicados por flash_args e decodifiquei tabela com MD5. Conferi checksums XOR dos segmentos e SHA-256 anexos às imagens ESP, digest do ELF no descritor da aplicação e versão m003d-0. Consistência local forte, sem assinatura ou prova de build reproduzível.
- Diretórios privados superiores e da compilação 0700, entrada local 0600, frozen 0500 e quatro arquivos 0400 do usuário, um link cada. Nenhum arquivo regular do build com bits para grupo/outros. Comparei as duas entradas Wi-Fi com sdkconfig e sdkconfig.h sem exibi-las. Uma ocorrência literal de cada na aplicação, zero no manifesto, configure.log, build.log, bootloader e tabela. Isso não cobre toda representação possível. Tratar build inteiro, ELF, configurações geradas, memória, flash, dumps e capturas como privados. CONFIG_SECURE_BOOT e CONFIG_SECURE_FLASH_ENC_ENABLED desligados no build. WIFI_STORAGE_RAM não retira as credenciais da imagem. Os modos não protegem contra o proprietário, root ou cópias. O token público identifica conteúdo, não autentica quem executa. O fingerprint dos inputs depende diretamente das credenciais. Manter privado mesmo se a compilação variar. Não publicar hashes adicionais sensíveis, logs brutos ou credenciais. Planejar rotação e descarte com 00i em missão própria.
- Comparação direta com bootloader M003-D 4f529b3c… de 20464 bytes. Dos 39 bytes distintos, seis nos offsets decimais 77, 84, 85, 87, 88 e 91 pertencem ao texto de compilação (Dec 14 2026 23:39:39 e Dec 15 2026 18:02:32). Restam o checksum em 20431 e os 32 bytes de digest em 20432–20463. Ambos validados independentemente. CONFIG_BOOTLOADER_COMPILE_TIME_DATE=y. Nenhuma outra diferença, sem inferir causa exclusiva para a diferença da aplicação.
- LED habilitado, GPIO21 GRB, branco 255/255/255 limitado por componente a 16/255, quadro ON 10 10 10 em hexadecimal. Intervalo mínimo de 20 ms desde o término observado. Timeout de 20 ms desde submissão, avaliado por polling se não houver conclusão, com isolamento. O contador de conclusão é verificado primeiro. Não há garantia de detecção exatamente aos 20 ms. ELF com rmt_transmit, e9p_ws2812_apply_poll e on_done em IRAM para o callback, sem rmt_tx_wait_all_done. PSRAM desativada. [Waveshare documenta GPIO21 e WS2812](https://www.waveshare.com/wiki/ESP32-S3-Zero) para a referência. Confirmar com 00i modelo, pinagem, alimentação estável, USB e ausência de ligação conflitante na unidade. A inicialização mantém o pino intocado até pedido. Branco não discrimina GRB de RGB.
- A [identificação anterior](https://github.com/maujabur/embedded-9p/tree/3de0bc08699a2f5f19694659631e59b84f2f26e8/docs/results/m003-id-20261215) mediu S3 rev. 0.2, flash 4 MB. Agora conferi só sysfs, udev e by-id, VID:PID 303a:1001, série alvo, destino ttyACM0. ModemManager ativo e ID_MM_CANDIDATE=1 indicam possibilidade de disputa, sem provar ocupação. A checagem de /proc do script é instantânea, limitada aos processos visíveis, feita uma vez antes das duas chamadas. O script compara substring do nome, sem releitura do MAC via ROM. Nenhuma garantia de exclusividade ou contra substituição entre verificações. Manter bancada exclusiva e parar se houver disputa.
- Repeti dry run no checkout da implementação com esptool 4.14.0 real, rc 0. Token alterado recusado. Revisei flash.sh, lib.sh e código instalado de esptool. O dry run sai antes do teste de symlink, dispositivo e ocupação. Verifiquei offline em memória que _update_image_flash_params mantém o bootloader byte a byte, cabeçalho 02 2f (DIO 80 MHz 4 MB). Nenhum rebuild. O [cliente D](https://github.com/maujabur/embedded-9p/blob/5cf54586922521ee648c51e21897401220d274bc/coordination/audits/20261215-0254_codex_m003d-led.py) é idêntico ao local. Executei run com respostas simuladas em memória em modo de dispositivo, cinco Topen OREAD e cinco Tread, nenhum Twrite. Testes host test_board, test_ws2812 e test_led_adapter passaram em cópia temporária em /tmp/m3f.1uYG. Sem inferência de execução na placa.

## Regiões calculadas e semântica de verificação

Limites inclusivos. Offsets alinhados, [setores de 4096 bytes](https://docs.espressif.com/projects/esptool/en/release-v4/esp32s3/esptool/basic-commands.html), conforme loader.py e cmds.py instalados. A última coluna mostra bytes que podem ser apagados além da imagem.

| Imagem | Bytes | Escrita e comparação | Apagamento esperado | Sobra |
|---|---:|---|---|---:|
| bootloader.bin | 20464 | 0x000000–0x004FEF | 0x000000–0x004FFF | 16 |
| partition-table.bin | 3072 | 0x008000–0x008BFF | 0x008000–0x008FFF | 1024 |
| app.bin | 741504 | 0x010000–0x0C507F | 0x010000–0x0C5FFF | 3968 |

188 setores previstos (5 + 1 + 182). Sem erase_flash, erase-all ou escrita de eFuse. Fora da gravação direta ficam 0x005000–0x007FFF, NVS 0x009000–0x00EFFF, phy_init 0x00F000–0x00FFFF e 0x0C6000–0x3FFFFF, inclusive sobra da factory de 1 MiB. O firmware pode alterar dados persistentes durante boot e calibração. NVS antiga pode impedir partida. Se pedir erase, parar e obter decisão específica, sem improvisar limpeza.

As duas invocações abaixo são expansão do script, **não rodar à parte**. Cada uma abre a porta, solicita default_reset para download, sincroniza inicialmente a 115200, carrega stub em RAM, pede 460800 e prevê hard_reset na conclusão normal. USB Serial/JTAG pode usar sequência própria e o baud nominal não mede vazão. Tentativas internas, falhas e reenumeração podem mudar a contagem física de resets. O stub é transitório e compatível com o manifesto. Qualquer mudança de política exige novo congelamento e outra autorização.

```bash
python -m esptool --chip esp32s3 -p "$PORT" -b 460800 --before default_reset --after hard_reset write_flash \
  --flash_mode dio --flash_freq 80m --flash_size 4MB \
  0x0 "$F/bootloader.bin" 0x8000 "$F/partition-table.bin" 0x10000 "$F/app.bin"
python -m esptool --chip esp32s3 -p "$PORT" -b 460800 --before default_reset --after hard_reset verify_flash \
  0x0 "$F/bootloader.bin" 0x8000 "$F/partition-table.bin" 0x10000 "$F/app.bin"
```

verify_flash usa flash_md5sum do dispositivo e MD5 local de cada intervalo, sem --diff. As três imagens já têm comprimento múltiplo de quatro. Não equivale a download integral independente, SHA-256 remoto, teste das sobras apagadas ou prova de boot. O script usa set -e. Se write falhar, verify pode não ocorrer. Se verify falhar, a gravação pode já ter iniciado o firmware.

## Procedimento futuro de 00i no server

**Nenhum comando de dispositivo está liberado por este texto.** Exigir parecer de 005 e autorização escrita de 00i identificando SHA da implementação, série e token completo da seção 3 de M003-E. Incluir explicitamente abertura da serial, stub, escrita e apagamento setorial, verificação, resets e Wi-Fi automático em rede segura. Autorizações separadas para monitor com reset e para uma conexão TCP somente leitura. Sem comando de LED, montagem, alteração de rede ou operação privilegiada.

### 1. Preparar sessão persistente

Usar SSH via Tailscale, dentro do server. Assegurar alimentação estável e recuperação local disponível se ROM exigir BOOT manual. Sem outro operador, IDE, monitor ou gerenciador usando a porta. Abrir sessão nova, sem gravação pública de terminal. Em queda de SSH, retornar com tmux attach -t e9p-f e consultar a execução existente. Nunca disparar outra por falta de resposta.

```bash
tmux new -s e9p-f
env -i HOME="$HOME" USER="$(id -un)" PATH=/usr/local/bin:/usr/bin:/bin LANG=C.UTF-8 TERM="$TERM" bash --noprofile --norc
```

No Bash limpo, executar por blocos. Em qualquer falha, parar. Usar o worktree destacado auditado. A variável T é lida de uma cópia confiável do token fornecida por 00i, nunca derivada do arquivo a autorizar.

```bash
umask 077
. "$HOME/.espressif/tools/activate_idf_v5.5.6.sh" || exit 1
set -eo pipefail
cd "$HOME/dev/agentes/projetos/embedded-9p-m003e/embedded/esp32"
test "$(id -u)" != 0
test "$(git rev-parse HEAD)" = 2967dd1a48c566282bc28f83dbf0441c6179eb75
test -z "$(git status --porcelain)"
S=68:EE:8F:DA:A8:58
PORT=/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_${S}-if00
B="$HOME/.e9p-bench/builds/5.5.6-20261215T210211Z-1223129-12213"
F="$B/frozen"
C="$HOME/.e9p-bench/m003d-led.py"
D=$(mktemp -d "$HOME/.e9p-bench/m003f.XXXXXXXX")
echo "$D"
read -rs -p 'Token aprovado de M003-E: ' T
echo
[[ "$T" =~ ^[0-9a-f]{64}$ ]]
test "$(sha256sum "$F/manifest.txt" | cut -d' ' -f1)" = "$T"
test "$(stat -c '%a:%u' "$F")" = "500:$(id -u)"
for p in "$F"/{manifest.txt,bootloader.bin,partition-table.bin,app.bin}; do
  test ! -L "$p"
  test "$(stat -c '%a:%u:%h' "$p")" = "400:$(id -u):1"
done
check_board_port() {
  test -L "$PORT" && test -c "$PORT" && test -r "$PORT" && test -w "$PORT" || return 1
  local dev props rc
  dev=$(readlink -e "$PORT") || return 1
  props=$(udevadm info -q property -n "$dev") || return 1
  grep -Fxq "ID_SERIAL_SHORT=$S" <<<"$props" || return 1
  grep -Fxq ID_VENDOR_ID=303a <<<"$props" || return 1
  grep -Fxq ID_MODEL_ID=1001 <<<"$props" || return 1
  command -v lsof >/dev/null || return 1
  rc=0
  lsof -nP "$dev" >"$D/holders" 2>"$D/holders.err" || rc=$?
  test "$rc" = 1 && test ! -s "$D/holders" && test ! -s "$D/holders.err"
}
check_board_port
args=(--manifest "$F/manifest.txt" --authorize "$T" --port "$PORT" --expect-serial "$S")
tools/flash.sh "${args[@]}" | tee "$D/dry.log"
```

Conferir SDK e comandos acima, ausência de overrides E9P, configuração local do esptool ou troca de porta. Rejeitar avisos de acesso inconclusivo. A ausência de ocupante visível não exclui processos privilegiados.

### 2. Somente após autorização de gravação e rede

Uma única chamada. O script passa de escrita a verificação automaticamente. Não há pausa para aprovação no meio.

```bash
check_board_port
set +e
tools/flash.sh "${args[@]}" --execute 2>&1 | tee "$D/flash.log"
codes=("${PIPESTATUS[@]}")
printf 'flash=%s tee=%s\n' "${codes[@]}" > "$D/flash.rc"
set -e
test "${codes[0]}" = 0
test "${codes[1]}" = 0
test "$(grep -c 'verify OK (digest matched)' "$D/flash.log")" = 3
grep -Fx 'write and verify finished' "$D/flash.log"
```

Inspecionar identidade em ambas as conexões, três regiões, stub, baud e resets. Em divergência de identidade, perda de porta, alteração de parâmetros, erro de comunicação, segurança, digest ou captura, suspender avanço e preservar evidência. Não desconectar durante escrita, não repetir, forçar, apagar ou mudar baud automaticamente. Considerar a placa em estado desconhecido e possivelmente online até confirmação.

### 3. Somente após autorização do monitor e reset adicional

Aguardar o mesmo by-id. Usar monitor diretamente para evitar ações de build do idf.py. Console secundário USB Serial/JTAG a 115200. O monitor pode reiniciar a placa e perder linhas iniciais. Saída privada. Encerrar com Ctrl-] após observar o início do serviço ou em até 90 s. Não usar atalhos de gravação, depuração ou novo reset.

```bash
check_board_port
python -m esp_idf_monitor --port "$PORT" --baud 115200 --target esp32s3 --open-port-attempts 1 "$B/e9p_esp32.elf" 2>&1 | tee "$D/boot.log"
```

Exigir boot estável com embedded-9p m003d-0, v5.5.6 e aviso de 9P aberto. Separar got IPv4, WS2812 GPIO21 com limites 16/20/20, LED port: onboard WS2812 via RMT e listening on tcp/5640. Se não houver logs suficientes, registrar inconclusivo. Parar por NVS, falha de inicialização, pânico, simulação, ciclo de resets ou ausência de IP. Não executar erase. Descobrir o IP pelo último got IPv4 do boot estável, conferindo se disponível a concessão DHCP da estação com o responsável da rede. Não inferir IP da série USB ou procurar por varredura.

### 4. Somente após autorização TCP de leitura

Após fechar o monitor, confirmar que o endereço segue atual e não houve reconexão ou reset. No mesmo server, conferir rota escolhida localmente antes de enviar qualquer pacote. Se a rota, endereço ou destinatário forem incertos, parar. Sem ping ou sondagem extra.

```bash
read -r -p 'IPv4 confirmado da placa: ' IP
python3 -I -c 'import ipaddress,sys; a=ipaddress.IPv4Address(sys.argv[1]); sys.exit(0 if a.is_private and not (a.is_loopback or a.is_link_local or a.is_unspecified or a.is_multicast or a.is_reserved) else 1)' "$IP"
ip -4 route get "$IP"
```

Validar manualmente interface, origem e gateway autorizados. Em seguida, uma tentativa.

```bash
test "$(sha256sum "$C" | cut -d' ' -f1)" = c45d65370658b79ebdc79643ae0d8423b8eab23cf29abe0a7a3e69bea2068e47
python3 -I "$C" "$IP" 2>&1 | tee "$D/read.log"
```

Sem --ciclo ou --sim. Exigir saída zero, versão de três linhas com protocol=9P2000 msize=4096 fids=64 e sdk=ESP-IDF v5.5.6, status de 96 bytes, led_req/led_app/led_cnf em ?, out=U, btn=?, três contadores zerados e três leituras ? seguidas de LF. Qualquer comando observado sem autorização é incidente de exposição. Timeout ou recusa deixa alcance/protocolo pendente. Não alterar rede para contornar. Guardar capturas sob D, revisar em privado, comunicar a 005 apenas resultados saneados e estado final da placa.

| Etapa | O que a evidência permite concluir |
|---|---|
| Escrita + verify | Correspondência dos três intervalos pelo digest da flash |
| Boot | Execução da versão anunciada e estabilidade durante observação |
| Wi-Fi e TCP | IPv4 indica associação com endereço. Listener é local. Só conexão do server demonstra alcance |
| 9P | Respostas válidas e estado inicial observados pelo cliente |
| RMT | Sem ensaio nesta etapa. out=U indica disponibilidade lógica. Conclusão futura requer comando autorizado e avanço de led_applied após callback |
| LED | Sem observador óptico, permanece sem confirmação. Nem Rwrite, nem callback, nem branco comprovam pinagem, ordem de cores ou emissão física |

005 deve registrar decisão de rede, confirmar pré-condições da unidade e recolher autorização específica de 00i. Aguardar despacho.

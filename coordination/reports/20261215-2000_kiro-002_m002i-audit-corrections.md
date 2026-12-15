# M002-I: correções dirigidas dos achados H1–H5 da auditoria M002-H

Primo 002 (Kiro). Despacho M002-I (mensagem de 005). Auditoria: [M002-H](../audits/20261215-1612_codex_m002h-wdiag.md), fixada em `6ea8b27289b0e3a9783c82ed030049d75185205e`. Base: `18da29011bad7981339edcea62f7ecabbfe09746` (ponta de `mission/m002g`). Implementação: `bb01176e8d33bd5c961f21b9ba078aca6e2c22ad`. Mesma branch e worktree. Sem montagem real, sudo, instalação, alteração de rede ou operação física. Nada integrado à main. Servidor (`src/`), critérios históricos e o resultado de M002-F A (65 passaram, seis falharam) não mudaram.

## Contraexemplos reproduzidos e corrigidos

Cada contraexemplo da auditoria virou teste (nomes `H1…H5` em `tests/test_wdiag.sh` e `tests/test_script_e2e.sh`), com gêmeo positivo.

**H1 segurança da montagem.** `SAFE` (identidade registrada, nenhum descendente, tabela legível) é consultado antes de cada preparação, antes das pré-condições de cada caso, de novo imediatamente antes do probe e depois dele. Sem confiança antes do probe, nada é executado (nem `ALIVE`). Perda em qualquer ponto chama o gancho `oracle_stop` do script: o corpo termina e só a limpeza protegida roda. Vale para todas as fases que usam o oráculo. No simulado de ponta a ponta: descendente inicial, descendente surgido antes da escrita 1, 3, 6 e 10, troca de ID, pilha no mesmo ponto e tabela ilegível; em todos nenhuma escrita depois da perda (contagem exata de chamadas ao probe) e nenhuma desmontagem emitida.

**H2 integridade.** Campos por caso reiniciados e exibidos como `<not taken>` (sem travar sob `set -u`, sem reaproveitar hash anterior). Registro com a janela completa do log (sem corte em 200 linhas) e tamanhos efetivos em bytes (`@4072`, `@4096`, `@N:C`, literal em bytes e não caracteres). O DIAG de `wseq` precisa ter exatamente as chamadas que os argumentos implicam, bem formadas, com `want` e `off` iguais ao pedido e coerentes com a linha RESULT; senão o caso é **INCONCLUSIVE** (`evidence=INCOMPLETE`), o corpo para. O probe não inicia se `E9P_PROBE_DIAG` não aceita acréscimo (exit 2, nada tentado) e sai com 4 se uma linha DIAG falha depois. Falha ao gravar o registro também torna o caso inconclusivo.

**H3 controles e correlação.** Controles são julgados em `client`, `protocol`, `state` e `evidence`: DIAG mostra todos os bytes escritos e fstat/fsync/close ok; o log mostra abertura por este probe, segmentos Twrite no fid aberto, na conexão que negociou, offsets contíguos a partir do pedido, contagens dentro do iounit, `rcount == count`, total igual ao pedido; o arquivo tem tamanho e sha256 esperados, calculados à parte a partir da referência. Cada controle usa um caractere de preenchimento distinto (`A`, `B`, `C`). Preparações rodam sob `timeout`, são relidas e cada caso parte de estado verificado (LED=0; scratch=referência por tamanho e hash). Falha de preparação ou de controle encerra o corpo. A recusa só é aceita se o primeiro segmento recebeu `Rerror` com o texto exato, no fid aberto, no offset pedido; fragmentação 4072 + 24, reutilização de número de fid (vale só entre open e clunk dentro da janela) e tags não globais foram tratadas. Há espera limitada (≤1 s) para o log assentar. `protocol=PASS` significa que o servidor construiu aquela resposta; não prova entrega ao processo (isso é `client`), e o registro diz isso.

**H4 configuração.** A fase `wdiag` impõe MSIZE=8192, EXPECT_NEGOTIATED=4096, `--msize 4096 --conns 1 --waiting 1` (qualquer ordem, nenhuma opção extra ou duplicada) e nenhum `-o`; desvio aborta antes de tocar em qualquer coisa. Depois da montagem, o par exato 8192→4096 no Tversion/Rversion, o msize do kernel, o teto do servidor e `conns=1 waiting=1` no banner precisam bater, senão aborta antes da primeira escrita diagnóstica. O iounit usado é 4072 e a janela aceita 4072 + 24.

**H5 portabilidade.** Offsets e comprimentos são validados (ERANGE, sinal, representabilidade em `off_t`, offset + comprimento) antes de abrir o arquivo; o `off` do DIAG é o valor usado. Contraexemplo `-m32` com 4294967296: agora exit 2, arquivo intocado, nada registrado. `pwrite` legado agora reporta erro isolado de `close` (antes retornava ok); `open`, `pwrite` e `wseq` testados com um probe cujo `close` falha (`tests/errno_probe_closefail.c`).

## Evidência executada (usuário comum)

`make test` em `bb01176`: gcc SAN=1, clang-19 SAN=1 e gcc -m32, todos exit 0. gcc SAN=1: codec 136685, core 1201619, TCP 613, falhas TCP 362, oráculo 155, **wdiag 176 (novo)**, guardas 213, simulação **186** (era 104), zero falhas. `-m32`: wdiag 175 (o ramo de offset 64 bits não se aplica) e o teste de 32 bits do probe rodou. `shellcheck -x -S warning tests/*.sh` limpo.

Mutações em cópia temporária do oráculo (todas detectadas, exceto a última): evidência sempre ok (51 falhas), sem checagem de fid, de offset, de contiguidade, de conexão, de `SESSION_PEER`, de `rcount`, de soma, de texto do Rerror, de `want`, de coerência RESULT/DIAG, gancho de parada desligado, `SAFE` sempre verdadeiro, reinício de campos por caso desligado. Sobrevivente: apagar o `rm -f "$f.diag"` de `run_probe`; é defesa em profundidade, pois o nome vem de `mktemp` e já é único; não há teste que o distinga.

## Limitações e decisões

- Nada disto foi observado contra v9fs real. O duplo de cliente (`tests/fake_kernel_probe.sh`) prova a lógica do instrumento, não o kernel. A correlação foi escrita sem observar o padrão real de segmentação do kernel: se ele enviar segmentos diferentes do suposto (primeiro segmento = recusado, contíguos, ≤ iounit), o resultado será **inconclusivo ou falha de protocolo**, não passe indevido. Isso é intencional, mas pode exigir ajuste após a primeira execução.
- Verificações por caminho têm um intervalo entre consulta e uso; a bancada precisa ser exclusiva. O intervalo foi minimizado, não eliminado.
- Pares com e sem fsync não são repetidos em ordem inversa; o registro diz qual chamada trouxe o erro e nada infere de causalidade pela ordem. Mantive quatro controles e seis recusas como no roteiro.
- Um hook de teste novo, `E9P_STUB_WIRE`, só vale em modo stub e injeta a linha Tversion; um desvio de msize no fio é testado por ele.
- Os critérios dos demais casos `expect_errno` (legados) continuam por `rerror_in_window`; a correlação estrita vale para `wseq`. Os registros novos também valem nas outras fases (só adicionam gancho de parada e campos).
- Possível incompatibilidade futura: `tests/fake_kernel_probe.sh` imita o formato atual do log verboso.

## Procedimento interativo

`docs/linux-write-diagnosis.md` foi atualizado (seção "Interactive procedure for 00i", tabela de correções, parâmetros fixos, como ler ABORT/INCONCLUSIVE/`client=FAIL`). Continua **bloqueado** até 005 liberar um SHA exato e 00i autorizar esse SHA e as operações; o roteiro precisa ser revisto de novo se a interface mudar.

## CI

SHA `bb01176e8d33bd5c961f21b9ba078aca6e2c22ad`, run [49595439494](https://github.com/maujabur/embedded-9p/actions/runs/49595439494): **verde** nos quatro jobs (host gcc com sanitizers, host clang com sanitizers, 32 bits, Cortex-M), verificado por `gh` após o push.

## Próxima ação

Revisão independente do SHA acima por 005/Codex. Aguardo despacho; não integro à main.

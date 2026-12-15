# M002-K: encerramento dos bloqueios J1–J3 do diagnóstico wdiag

Primo 002 (Kiro). Despacho M002-K (mensagem de 005). Auditoria: [M002-J](https://github.com/maujabur/embedded-9p/blob/b4ff0c3f4906c402da6b5fbc963e57eefffe649f/coordination/audits/20261215-1708_codex_m002j-wdiag.md), fixada em `b4ff0c3f4906c402da6b5fbc963e57eefffe649f`. Baseline: `bb01176e8d33bd5c961f21b9ba078aca6e2c22ad` (o relatório da M002-I, em `0435b0a`, ficou intacto). Implementação: `567f1f487793868bc4f505e0bac69e952b51ed37`, branch `mission/m002g`, mesmo worktree. Sem montagem real, sudo, instalação, rede ou operação física. Servidor (`src/`) e critérios históricos inalterados. Nada integrado à main.

## Reprodução antes da correção

Com o código de `bb01176`, as três variantes da auditoria foram escritas como testes de ponta a ponta (duplo `tests/fake_kernel_probe.sh`, `FK_HOOK_AT`, `FK_MODE=contradict`, `FK_MODE=rread`) e executadas antes de qualquer correção: **15 falhas, todas por falso passe** (saída preservada na sessão; as linhas relevantes):

- J1: diretório de evidências movido no primeiro probe, ou substituído, ou registro apagado: dez escritas, **zero registros, exit 0, "11 passed, 0 failed"**.
- J2: Rerror no primeiro segmento seguido de Rwrite para os 24 bytes restantes da mesma escrita: exit 0, "11 passed".
- J3: Rread (R117) em resposta a Twrite: os quatro controles passaram, exit 0.

(A variante de diretório sem permissão de escrita já falhava de forma segura, pela verificação de status do grupo de gravação.) Depois da correção os mesmos testes passam como regressões: nenhum produz resultado global positivo (ver abaixo).

## Correções

**J1, integridade dos registros.** Na fase `wdiag` (`DIAG_REQUIRED=1`): diretório ausente, link simbólico ou substituído (identidade `dev:inode` tomada na criação) torna o caso INCONCLUSIVE e encerra o corpo. Cada registro é composto, gravado em arquivo temporário, relido por hash, renomeado e confirmado pelo marcador `end-of-record`; cada etapa propaga falha. Antes de qualquer resultado positivo, `diag_verify_all 10` exige exatamente dez registros 001..010 (quatro controles e seis negativas), completos, com evidência consistente, e nada mais no diretório. Nas fases legadas a gravação continua opcional (comportamento anterior).

**J2, fragmentação e respostas contraditórias.** `wire_check` agora retorna 0 (consistente), 1 (contradição definitiva) ou 2 (ambíguo). A recusa exige o texto exato no primeiro segmento e a mesma recusa em todo segmento posterior; sucesso depois de recusa ou erro divergente é FAIL. Mais de um open na janela, fragmentos em fids diferentes, clunk e reabertura do mesmo número entre fragmentos, e primeiro segmento recusado diferente de min(tamanho, iounit) são ambíguos: o caso é INCONCLUSIVE, o corpo para, nunca há passe. Não se impõe uma segmentação única, nem clunk síncrono, nem tags únicas.

**J3, tipos de resposta.** Toda troca da janela, inclusive intermediárias (walk, stat, clunk), deve ser par T/R da tabela 9P2000 ou Rerror; Ropen (24 bytes), Rwrite (11) e Rclunk (7) têm o tamanho conferido; Rwrite sem `rcount` falha. Rread não valida controle de escrita.

**Segurança e parada estrutural.** O portão `SAFE` agora é consultado entre grupos de operações independentes: antes e depois da verificação de sessão, da pré-condição, entre `stat` e hash de cada snapshot, entre a escrita de uma preparação e sua releitura, entre `stat` e hash de `chk_file`, depois do probe e antes de cada leitura posterior (as leituras do estado posterior e das ausências). Falha de sessão, de amostragem do estado ou de conexão é estrutural e encerra o corpo (`ORACLE_STRICT=1` na fase wdiag); divergência do cliente ou da resposta do servidor é resultado diagnóstico e o ensaio continua. O intervalo irredutível entre verificação e uso continua e exige bancada exclusiva (documentado).

**Robustez.** `fstat`, `fsync` e `close` com retorno diferente de 0 ou -1 invalidam a evidência. `run_probe` usa diretório privado por chamada, remove qualquer entrada DIAG existente (e falha com rc 125 se não conseguir). O probe recusa um arquivo DIAG que já tem conteúdo (exit 2, nada tentado). Preenchimentos dos controles são escolhidos (`pick_fill`) para realmente alterar a referência e diferir entre si. Documento: referência aos comandos privilegiados corrigida (itens 1, 2, 3, 5, 7, 9 e 8 só como recuperação; 4, 6 e 10 excluídos), procedimento interativo substituído pelo roteiro revisado da M002-J (verificação de kernel, `TMPDIR`, comandos exatos), tabela de leitura corrigida (`client=FAIL` não é uma única coisa; divergência isolada com infraestrutura íntegra é resultado diagnóstico válido).

## Evidência executada (usuário comum)

`make test` em `567f1f4`: gcc SAN=1, clang-19 SAN=1 e gcc `-m32`, todos exit 0. gcc SAN=1: codec 136685, core 1201619, TCP 613, falhas TCP 362, oráculo 155, **wdiag 236** (era 176), guardas 213, simulação **206** (era 186). `-m32`: wdiag 235, simulação 206. `shellcheck -x -S warning tests/*.sh` limpo.

Mutações em cópia temporária (cada uma deve fazer a suíte falhar): detectadas a checagem de pares T/R, sucesso após recusa, erro divergente, múltiplos opens, primeiro segmento incomum, rastreio de clunk, tamanho do Rwrite, registro obrigatório, identidade do diretório, contagem final, marcador final, faixa de retornos, portão entre `stat` e hash em `chk_file` e portão de snapshot (este depois de corrigir um teste meu que acertava a chamada errada). Sobreviventes, todos equivalentes ou redundantes: (a) checagem de fids diferentes entre fragmentos, coberta pela de múltiplos opens, pois dois fids exigem dois opens; (b) releitura por hash do registro, que só falharia diante de corrupção de disco, não reproduzível sem injeção; (c) remoção do arquivo DIAG prévio em `run_probe`, que na mutação vira erro rc 125 (falha de forma segura, o mesmo resultado observável).

## CI

SHA `567f1f487793868bc4f505e0bac69e952b51ed37`, run [49651954891](https://github.com/maujabur/embedded-9p/actions/runs/49651954891): **verde** nos quatro jobs (gcc e clang com sanitizers, 32 bits, Cortex-M), verificado por `gh` após o push.

## Limites que dependem do v9fs real

O instrumento supõe, e só um v9fs real confirma: um único fid aberto durante toda a chamada; primeiro segmento de escrita recusada com min(tamanho, iounit) bytes; recusa que encerra o envio ou continua com segmentos igualmente recusados; fragmentos contíguos de até 4072 bytes; clunk depois do último fragmento; tamanhos Ropen 24, Rwrite 11, Rclunk 7 no log do servidor. Qualquer desvio aparece como FAIL ou INCONCLUSIVE (nunca como passe) e pode exigir ajuste do instrumento após a primeira execução. Os registros do duplo de cliente provam a lógica do instrumento, não o comportamento do kernel. A verificação por caminho tem um intervalo entre consulta e uso que só a bancada exclusiva fecha.

## Próxima ação

Revisão independente do SHA acima. Roteiro interativo continua bloqueado até SHA liberado por 005, autorização de 00i e revalidação. Aguardo despacho; não integro à main.

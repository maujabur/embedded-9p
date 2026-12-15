# M002-G: instrumental de diagnóstico de escrita

Primo 002 (Kiro). Despacho M002-G (mensagem de 005; arquivo de missão não publicado). Diagnóstico de origem: [M002-F A](https://github.com/maujabur/embedded-9p/blob/0e1fc78ac54b8a79c1a6db527b82b7e396aa9005/coordination/reports/20261215-0140_codex_m002f-a-diagnostico.md). Base: `65fa7619a1a0762ae2026511ecf674bb5c1cee83` (SHA validado em Linux). Branch nova `mission/m002g`, worktree `../embedded-9p-m002g` (a branch `mission/m002e` ficou intocada). Implementação: `e63f87d87179a4de9763e15467f79d67c8679b7d`. Nenhuma montagem, operação privilegiada, mudança de kernel ou de opção de montagem.

## Entregue

1. **Probe** (`tests/errno_probe.c`). Com `E9P_PROBE_DIAG=<arquivo>`, uma linha `DIAG v1 step=<chamada> ret=<retorno> errno=<NOME|-> [off] [want]` por chamada: retorno da syscall, quantidade escrita (retorno de write/pwrite), errno só se `ret < 0`, e `close` como linha separada (antes o close após escrita curta ou falha era descartado). `RESULT`, códigos de saída e gramática inalterados. O dado escrito nunca é gravado, só o tamanho. Operação nova `wseq PATH FLAGS OFFSET DATA [fsync]`: open, uma escrita (`-` = write, número = pwrite), fstat, fsync opcional e close, todos tentados mesmo após erro ou escrita curta, para que um erro diferido tenha onde aparecer. Escrita de zero bytes é erro de uso. Sonda privilegiada não recebe a variável.
2. **Oráculo** (`tests/lib_errno_oracle.sh`). Três veredictos separados: `client` (propagação ao processo), `protocol` (Rerror esperado na janela do probe, `n/a` sem exigência), `state` (sessão, conteúdo, ausências, mesma conexão). Todos precisam passar; critérios históricos preservados. Falha de `client` já não oculta os outros dois. Gancho opcional `SAFE`: se a montagem deixar de ser exatamente a nossa ou houver mount abaixo, `state=SKIPPED`, o caso falha e nenhuma operação nova é feita. Retorno de 0 bytes para pedido positivo continua `status=short`, nunca recusa válida (testado em expect e observe, com e sem evidência do servidor).
3. **Registros por caso** (`DIAG_DIR`, em `mount_smoke.sh`: `$OUT/diag/NNN-<caso>.txt`): argumentos (dado substituído pelo tamanho), rc e saída bruta, linhas DIAG, janela `n0..n1` do log do servidor, estado antes e depois, veredictos.
4. **Log do servidor** (`src/posix/e9p_tcp.c`, só com `-v`): sufixo ` [tag=N fid=F off=O count=C rcount=R]` conforme o tipo (fid: walk, open, create, read, write, clunk, remove, stat, wstat; off/count: read e write; rcount: contagem de Rread/Rwrite). Apenas números, limitados ao tamanho declarado do quadro; o texto histórico é prefixo inalterado da linha (oráculo e `lib_msize.sh` seguem casando). Nenhuma resposta, estado ou semântica muda.
5. **Ensaio mínimo**: fase `wdiag` de `mount_smoke.sh` e [docs/linux-write-diagnosis.md](../../docs/linux-write-diagnosis.md). Controles válidos (LED `1\n`; scratch 1 e 4072 bytes, com e sem fsync) e seis recusas independentes (LED `2\n` com e sem fsync, LED `x`; scratch 1 byte e 4096 além da capacidade, o último também com fsync), mesmas expectativas da fase funcional. Privilégios: os da fase funcional menos os três probes root. A tabela de leitura do documento distingue erro imediato, erro diferido (fsync/close) e erro que nunca chegou ao processo.

## Decisão que 005 deve confirmar

O item 4 altera `src/posix/e9p_tcp.c` (transporte), embora só o texto do log verboso. A missão pediu a correlação e a M002-E proibia mexer no transporte; tratei o pedido atual como a autorização. Se 005 preferir, esse arquivo pode ser revertido sem afetar o resto; o oráculo e o probe funcionam sem ele, só perdem a correlação por tag/fid/offset/count.

## Evidência (executada, usuário comum)

`make test`: gcc SAN=1, clang-19 SAN=1 e gcc -m32: codec 136685, core 1201619, TCP 613 (+14), falhas TCP 362, oráculo 155 (era 114), guardas 213, simulação 104 (era 82), zero falhas. `shellcheck -S warning -x` limpo. O probe sozinho foi exercitado em `/dev/full` (ENOSPC imediato, fsync EINVAL, close 0) e `/dev/null`.

Novos testes: veredictos separados e independentes; zero bytes; falha de client com estado alterado e sessão morta; `SAFE` (nenhuma operação extra); registro com janela e sem payload; sonda privilegiada sem variável; `wseq` (cinco linhas DIAG, uso inválido, offset); fase `wdiag` inteira num diretório comum (dez registros, controles passam, todo caso de recusa falha porque nada pode ser recusado, sem RESIDUE); `test_log_correlation` (campos presentes, payload ausente, linha de Tversion intacta).

Mutações em cópia temporária: vazar dados no log (falha em test_tcp), voltar ao retorno antecipado do oráculo (falha nos casos de três veredictos), aceitar `short` como recusa (falha em C5 e nos casos de zero bytes).

CI do SHA `e63f87d87179a4de9763e15467f79d67c8679b7d`, run [49445840949](https://github.com/maujabur/embedded-9p/actions/runs/49445840949): gcc com sanitizers, 32-bit e Cortex-M passaram; **host clang com sanitizers falhou** no passo `make CC=clang SAN=1 test` (exit 2). Não consegui ler o log (HTTP 403 sem direitos de admin; as anotações só trazem o código de saída) nem pedir nova execução. Não reproduzi: um clone limpo do SHA publicado com `clang` (clang-19 local) e `SAN=1` passou tudo (codec, core, TCP 613, falhas TCP 362, oráculo 155, guardas 213, simulação 104). O runner usa o clang do Ubuntu, provavelmente mais antigo, e não há como confirmar a versão. A run [49447070769](https://github.com/maujabur/embedded-9p/actions/runs/49447070769) do commit de relatório `621ea7a` (mesmo código) repetiu exatamente o resultado: só o job clang falha, exit 2. A falha é reprodutível na CI e não é intermitente. Ela não existia em `65fa761`, portanto vem desta mudança. Localmente também passaram `clang-19 -Weverything` (nenhum aviso novo além dos dois `-Wformat-nonliteral`, já presentes no padrão de `logf_`) e uma execução com `ASAN_OPTIONS` estritas (stack-use-after-return, invalid pointer pairs). A causa **não foi identificada**; o mais provável é uma diferença de diagnóstico ou de runtime do clang do runner (provavelmente 18) em relação ao clang-19 local. **Bloqueio:** a página e a API exigem login para mostrar o log (HTTP 403), e o `gh` local não está autenticado. Peço a 005 ou 00i o log do job clang de qualquer uma das duas runs. Não corrigi às cegas.

## Limitações

- Nada disto foi observado contra um cliente v9fs real; a fase `wdiag` e os registros só valem depois que 00i autorizar a execução. Os resultados da validação anterior continuam como estão.
- O corpo de `wdiag` não é exercido contra recusas reais sem montagem; a simulação prova o ciclo de vida, o fluxo e os registros.
- Comparar chamada única com Bash/`dd` sob rastreamento, outro kernel ou outras opções fica fora (precisa de autorização própria).
- `DIAG_DIR` e `SAFE` agora também valem nas fases existentes (só acrescentam registro e uma checagem de propriedade).

## Próxima ação

Revisão de 005 do SHA `e63f87d87179a4de9763e15467f79d67c8679b7d` e decisão sobre o item de transporte. Depois, autorização exata de 00i para `tests/mount_smoke.sh -p wdiag`. Aguardo despacho.

## Correção da CI clang (2026-12-15)

005 obteve o log da run 49447070769, job 152210881724 (runner Ubuntu 26.04.1). Causa: `tests/test_tcp.c:1369`, `strstr` da glibc 2.43 é uma macro `_Generic` que preserva `const`; clang em `-std=c99 -pedantic -Werror` a rejeita (`-Wc11-extensions`). A falha era de compilação; nenhum teste chegou a rodar. A glibc local é 2.41, sem essa macro, e por isso o erro não se reproduzia aqui.

Correção mínima: chamar `(strstr)(line, needle)`, que usa a função e não a macro, com comentário. Era o único uso, no diff desta missão, das funções que a glibc 2.43 transformou em macros genéricas (strchr, strrchr, strstr, strpbrk, memchr, bsearch e afins). C99, `-pedantic`, `-Werror` e os sanitizers continuam como estavam; runner e flags não mudaram.

- Commit: `68fc8f12379e6a74c92b51b35c0370ccd042402a`.
- Local: gcc SAN=1, clang-19 SAN=1 e gcc -m32 com os mesmos totais de antes, zero falhas; `shellcheck` limpo.
- CI do SHA `68fc8f1`, run [49450551113](https://github.com/maujabur/embedded-9p/actions/runs/49450551113): status geral Success. A matriz usa `fail-fast: false`, logo os quatro jobs passaram (host gcc com sanitizers, host clang com sanitizers, host 32-bit, Cortex-M). Confirmei pela página pública porque a API sem autenticação atingiu o limite de requisições.

005 aprovou a instrumentação de `e9p_tcp.c` e a branch/worktree independente. Próxima ação: revisão de 005 do SHA `68fc8f12379e6a74c92b51b35c0370ccd042402a`; depois, autorização de 00i para `tests/mount_smoke.sh -p wdiag`.

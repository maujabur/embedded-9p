# M002-F A — seis escritas sem progresso no cliente Linux

Codex, diagnóstico independente para 005 e 00i, 2026-12-15T01:40:00Z. [D007](../DECISIONS.md) · [#2](https://github.com/maujabur/embedded-9p/issues/2) · [Roteiro de 00i](https://github.com/maujabur/embedded-9p/blob/936d731478792ad9f44ff3b60e32fef4fbce586e/coordination/reports/20261215-0103_codex_m002f-00i.md). Publicação sobre 8d7141d761c8bdd58f9aa00d7e3f945cc442d3bb, evidências em 78cec29ce082975d36587b93ad265f235d231581.

**Manter A reprovada, 65 passaram e 6 falharam. B–F não executadas.** O servidor gerou as recusas esperadas. O cliente observou zero bytes em seis chamadas com tamanho positivo. O caminho de escrita sem cache do kernel explica esse resultado com alta confiança. O instrumento detectou corretamente o desvio. A atribuição de errno à primeira chamada a partir de resultados históricos de comandos compostos é frágil. Não mudar expectativas nem aceitar zero como prova de recusa.

## Medições e correlação

Execução interativa de 00i em server, 01:25:00–01:27:10 UTC, fase funcional 20261215T012652Z-1004146. SHA 65fa7619a1a0762ae2026511ecf674bb5c1cee83, Linux 6.12.101+deb13-amd64 (Debian 6.12.101-1), 9P2000 TCP loopback 5640, cache=none, cliente 8192, servidor e negociação 4096. [CI do SHA](https://github.com/maujabur/embedded-9p/actions/runs/49424160472) verde. Pré-requisitos de host aprovados, inclusive oráculo 114/114, guardas 213/213 e simulação 82/82. Os sinais nos autotestes são deliberados.

Linhas de [A.log](../../docs/results/m002f-a-20261215/evidence/A.log), [results.txt](../../docs/results/m002f-a-20261215/run/results.txt) e [server.log](../../docs/results/m002f-a-20261215/run/server.log). As [seis saídas](../../docs/results/m002f-a-20261215/run/failures.txt) têm status short, RC 3 inferido da gramática validada. As [oito recusas](../../docs/results/m002f-a-20261215/run/refusals.txt) são Twrite (118) com Rerror (107).

| Caso | A / results | Entrada | Retorno / pedido | Esperado no probe | Linha do servidor e texto |
|---|---|---|---|---|---|
| 1 | 46 / 79 | LED `2\n` | write 0/2 | EIO | 3801 Invalid argument |
| 2 | 56 / 89 | scratch, offset 16384, bytes x | pwrite 0/4096 | ENOSPC | 3936–3937 No space left on device |
| 3 | 59 / 92 | LED `11` | write 0/2 | EIO | 4045 Invalid argument |
| 4 | 60 / 93 | LED `x` | write 0/1 | EIO | 4086 Invalid argument |
| 5 | 61 / 94 | LED `10` | write 0/2 | EIO | 4127 Invalid argument |
| 6 | 62 / 95 | LED `1\n\n` | write 0/3 | EIO | 4168 Invalid argument |

Atribuição por ordem no [roteiro fixado, linhas 236–265](https://github.com/maujabur/embedded-9p/blob/65fa7619a1a0762ae2026511ecf674bb5c1cee83/tests/mount_smoke.sh#L236-L265), padrões open/wstat/write/clunk e controles válidos entre os grupos. O primeiro rótulo diz echo, mas invoca o probe com wronly,trunc. Nos cinco casos de LED, T126 recebe R127 antes da recusa de T118. A conexão 127.0.0.1:38540 foi admitida na linha 3 e fechada na 41306, sem reconexão no intervalo. O [transporte](https://github.com/maujabur/embedded-9p/blob/65fa7619a1a0762ae2026511ecf674bb5c1cee83/src/posix/e9p_tcp.c#L687-L699) registra a resposta antes de drená-la. Não há captura de rede, tag, fid, offset, contagem ou janela gravada por probe. A correlação é forte, sem prova individual de entrega nem distinção direta entre os dois payloads de dois bytes do segundo grupo.

**Por que oito recusas para seis falhas?** O iounit calculado é 4096 − 24 = 4072. O pwrite de 4096 admite divisão em 4072 + 24, offsets 16384 e 20456, ambos fora da capacidade. As duas recusas consecutivas após um único open são compatíveis com essa divisão. Oito Twrites bem-sucedidos nas linhas 3878–3885 também são compatíveis com quatro blocos de 4096 no preenchimento anterior. São cálculos, não tamanhos medidos no fio. A terceira recusa por espaço, linha 4229, vem depois das cinco recusas de LED e corresponde ao dd separado de quatro bytes a partir de 16384. Esse teste repõe scratch com 100 bytes, descarta stderr e compara MD5. Seu PASS não verifica o estado dos 16 KiB imediatamente após o caso 2.

A leitura posterior ao caso 1 confirmou LED 0. Depois dos casos 3–6 e de uma abertura vazia com truncamento, LED 1. Não há comprovação individual de estado posterior nos seis casos. O [registro final](../../docs/results/m002f-a-20261215/evidence/final) mostra ambos os pontos ausentes, sem linhas de montagem, processos selecionados ou listener, com 9p, 9pnet_fd e 9pnet residentes. O servidor contabilizou 21 admissões, 41660 frames, zero drops e timeouts, 3800 opens e 3800 clunks. Os 20 ciclos internos de A terminaram. A.rc e exit indicam 1. Nenhum avanço para B.

## Separação das causas

**Implementação do servidor.** [synth.c](https://github.com/maujabur/embedded-9p/blob/65fa7619a1a0762ae2026511ecf674bb5c1cee83/examples/synth.c#L116-L145) valida antes de mudar LED ou conteúdo de scratch. O contador de tentativas pode avançar. [h_write](https://github.com/maujabur/embedded-9p/blob/65fa7619a1a0762ae2026511ecf674bb5c1cee83/src/e9p_core.c#L594-L616) encaminha retorno negativo a put_err antes de construir Rwrite. Nenhum indício de Rwrite(0) nesses casos.

Controle independente em memória, sem socket, ligado às cópias de synth.o, libe9p_tcp.a e libe9p.a da própria fase. [Fontes e resultado](../../docs/results/m002f-a-20261215/control). Frames construídos e conferidos diretamente. Cinco entradas inválidas de LED e os dois fragmentos calculados de scratch devolveram R107 com texto e tag exatos. Conteúdo e EOF preservados após cada recusa, incluindo o rand16k original. Esse controle isola núcleo e provedor. Não reconstrói o tráfego real. Para reproduzir fora da árvore, apontar L para o checkout fixado, R para a pasta funcional preservada e C para control, em diretório temporário vazio:

```bash
gcc -Wall -Wextra -I"$L/include" -I"$L/examples" "$C/control.c" \
  "$R/bin/synth.o" "$R/bin/libe9p_tcp.a" "$R/bin/libe9p.a" -o control
python3 "$C/control.py" "$R/rand16k" >actual.txt && cmp actual.txt "$C/control.txt"
```

**Cliente Linux, hipótese causal principal.** Leitura estática dos fontes stable v6.12.101 e inspeção dos módulos Debian em disco. Não houve observação dinâmica interna do kernel.

1. [fid.h](https://github.com/gregkh/linux/blob/v6.12.101/fs/9p/fid.h#L48-L60) e [vfs_file.c](https://github.com/gregkh/linux/blob/v6.12.101/fs/9p/vfs_file.c#L401-L413) encaminham a escrita sem cache a netfs. [vfs_addr.c](https://github.com/gregkh/linux/blob/v6.12.101/fs/9p/vfs_addr.c#L54-L61) entrega o comprimento ou o erro a netfs. O limite de subpedido vem de [wsize](https://github.com/gregkh/linux/blob/v6.12.101/fs/9p/vfs_addr.c#L120-L122) e [write_issue.c](https://github.com/gregkh/linux/blob/v6.12.101/fs/netfs/write_issue.c#L269-L304).
2. [client.c](https://github.com/gregkh/linux/blob/v6.12.101/net/9p/client.c#L544-L574) traduz Rerror textual pela [tabela 9P](https://github.com/gregkh/linux/blob/v6.12.101/net/9p/error.c#L59-L69). Invalid argument mapeia inicialmente para **EINVAL**, No space left on device para **ENOSPC**. Isso não determina o retorno final da syscall.
3. [write_collect.c](https://github.com/gregkh/linux/blob/v6.12.101/fs/netfs/write_collect.c#L428-L447) registra falha no fluxo e no mapping. Na [conclusão](https://github.com/gregkh/linux/blob/v6.12.101/fs/netfs/write_collect.c#L564-L596) não se vê propagação desse erro para wreq->error. Com a [requisição zerada](https://github.com/gregkh/linux/blob/v6.12.101/fs/netfs/objects.c#L30-L37) e sem progresso, [direct_write.c](https://github.com/gregkh/linux/blob/v6.12.101/fs/netfs/direct_write.c#L106-L124) pode devolver transferred igual a zero ao chamador síncrono. O módulo netfs local também consulta erro e depois quantidade nessa ordem. É uma explicação específica para os seis zeros, consistente com perda do erro imediato na implementação netfs.
4. [mapping_set_error](https://github.com/gregkh/linux/blob/v6.12.101/include/linux/pagemap.h#L238-L255) registra AS_ENOSPC ou AS_EIO para outros erros. [filemap_check_errors](https://github.com/gregkh/linux/blob/v6.12.101/mm/filemap.c#L354-L365) pode consumi-los [em chamada posterior](https://github.com/gregkh/linux/blob/v6.12.101/mm/filemap.c#L676-L700). Isso oferece explicação plausível para EIO e ENOSPC históricos. Não há trace demonstrando em que chamada apareceram.

**Instrumental e expectativa.** [errno_probe.c](https://github.com/maujabur/embedded-9p/blob/65fa7619a1a0762ae2026511ecf674bb5c1cee83/tests/errno_probe.c#L109-L150) faz uma única chamada, separa negativo de contagem curta e não inventa errno. O fechamento após escrita curta e o de pwrite não têm seu resultado registrado. O [oráculo](https://github.com/maujabur/embedded-9p/blob/65fa7619a1a0762ae2026511ecf674bb5c1cee83/tests/lib_errno_oracle.sh#L169-L218) falha corretamente em short:3. O retorno antecipado na linha 182 impede a avaliação posterior de sessão, estado e Rerror. Os limites n0/n1 foram calculados, mas não persistidos. A saída temporária do probe é removida por run_probe, ficando sua linha embutida no FAIL.

O [histórico em 6.12.113](https://github.com/maujabur/embedded-9p/blob/65fa7619a1a0762ae2026511ecf674bb5c1cee83/docs/results/functional-64fids.txt#L68-L86) registra mensagens de Bash e dd, sem isolar a primeira syscall. A troca para probe de chamada única tornou visível a diferença. Comparei também os fontes stable 6.12.113. O coletor de escrita é idêntico e a [seleção do retorno síncrono](https://github.com/gregkh/linux/blob/v6.12.113/fs/netfs/direct_write.c#L106-L124) permanece. Não atribuir o contraste só à versão do kernel nem afirmar que houve regressão no servidor.

## Proposta a 005

1. Preservar o FAIL de compatibilidade e os critérios atuais. Separar futuramente os veredictos de recusa do protocolo, integridade do conteúdo e propagação de erro ao processo. Nunca aprovar short, sucesso parcial ou erro local como substituto de errno.
2. Em missão de instrumental, persistir operação, retorno, errno somente se negativo, resultado separado de close, n0/n1, estado e sessão mesmo em falha quando seguro. No servidor registrar tag, fid, offset e count sem payload. Evitar novas operações quando houver ABORT, RESIDUE ou dúvida de propriedade.
3. Só após autorização própria, comparar chamada única com Bash/dd sob rastreamento restrito ao cliente comum. Usar casos independentes com mesma revisão e configuração, primeiro 1 e 4072 bytes, depois 4096 em scratch cheio. Distinguir primeira chamada de erro diferido em nova operação ou fsync e fechamento. Não repetir comandos de dispositivo automaticamente. Se confirmado, preparar reprodutor mínimo para mantenedores 9p/netfs. Não propor atualização do host como correção comprovada.

## Custódia

[Inventário SHA-256](../../docs/results/m002f-a-20261215/originals.sha256) dos 46 arquivos de evidence/ e linux/build/, inclusive objetos, binários e dados aleatórios. Hashes do servidor e probe conferem com results.txt linha 8. Cópia integral privada verificada dos 851 arquivos da raiz fornecida, inclusive metadados Git, tar.gz SHA-256 627e3b4150d4c90ca4e4dae6dcdd4a3589f47a1ee9d3382e52ba7670c09ada83. Originais mantidos. Publicados somente textos e controle externo. server.log integral, demais logs com raiz temporária abreviada e espaços finais normalizados. [Manifesto publicado](../../docs/results/m002f-a-20261215/SHA256SUMS). Sem alteração de implementação, expectativa ou interface, montagem, privilégio ou operação física nesta investigação. CI desta publicação pendente na redação.

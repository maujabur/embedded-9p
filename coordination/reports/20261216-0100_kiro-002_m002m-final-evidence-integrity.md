# M002-M: integridade final das evidências (L1, L2, parada por estado, autoteste, mutações)

Primo 002 (Kiro). Despacho M002-M (mensagem de 005). Auditoria: [M002-L](https://github.com/maujabur/embedded-9p/blob/0a8ff05c2d99c5670e4fc97a50b7da1d364b1720/coordination/audits/20261215-2150_codex_m002l-wdiag.md), fixada em `0a8ff05c2d99c5670e4fc97a50b7da1d364b1720`. Baseline de implementação: `567f1f487793868bc4f505e0bac69e952b51ed37`. Implementação: `8590e4aa8efcc1719b298a2b6297152d9eb85eb6`, branch `mission/m002g`; os relatórios anteriores (M002-G, I, K) ficaram intactos. Sem montagem real, sudo, instalação, rede ou operação física; sem intervenção na bancada do Primo 003. Servidor, critérios históricos (M002-F A: 65 aprovações, seis falhas) e main não foram tocados. A correlação do protocolo não foi redesenhada.

## Reprodução antes da correção

Os testes novos foram executados contra a biblioteca de `567f1f4`: **17 falhas**, todas falsos passes ou ausência de parada:

- L1: filtro de indentação que consome a entrada e falha (a injeção da auditoria) e filtro que sai com 0 descartando linhas: o caso passou e gravou o registro sem linhas DIAG nem trocas brutas; leitura da janela com log inexistente retornou 0.
- L2: conteúdo de 002 copiado sobre 001, remoção das linhas DIAG, edição do conteúdo, troca de nomes, dois registros do mesmo caso, e diretório de arquivos plausíveis sem referência: todos certificados pela conferência final.
- Parada por estado: alteração de `gpio/led` pela recusa terminava o ensaio só no fim, com as dez chamadas.

## Correções

**L1.** O registro é composto em memória, cada componente com status verificado, sem pipeline que esconda a falha do último estágio. A janela do log é lida por duas ferramentas distintas (as leituras devem coincidir e ter `n1 − n0` linhas). O bloco DIAG e a janela são indentados por um filtro e por um laço de shell independente, e os dois resultados devem ser idênticos: filtro que falha, ou sai 0 com linhas perdidas, vira erro, não seção vazia. O marcador `end-of-record` só é acrescentado depois de composição bem-sucedida. O arquivo temporário é relido por hash, renomeado e confere de novo. Qualquer falha é INCONCLUSIVE, não deixa arquivo, e encerra o corpo antes da preparação seguinte.

**L2.** Para cada registro concluído o processo guarda, na memória e no momento da conclusão, nome, caso e sha256 do arquivo completo (`REC_NAME`, `REC_CASE`, `REC_HASH`, por sequência). `diag_verify_all` recompara os dez arquivos com essas referências, mais identidade do diretório, contagem de entradas, arquivos regulares sem links, e dez casos distintos, antes de qualquer resultado positivo. As referências não são geradas só no encerramento.

**Parada por estado.** Na fase wdiag, diferença amostrada antes/depois, pós-condição que lê algo diferente, ou caminho que existe depois de criação recusada passam a ser estruturais: o registro é gravado primeiro (evidência preservada) e o corpo termina antes da próxima preparação. Divergência isolada de client ou de protocolo com estado íntegro continua sendo resultado diagnóstico e o ensaio prossegue (teste dedicado).

**Autoteste.** `h0`/`h0b` não dependem mais do primeiro byte aleatório: o controle de um byte usa uma letra que difere da referência (`pick_fill`). Demonstrado com referências começando por A, por B e aleatória (sucesso do controle, recusa da pré-condição do segundo). Mostrei também que o preenchimento fixo A de antes não altera nada quando a referência começa com A, e que `pick_fill` devolve B nesse caso.

## Evidência executada (usuário comum)

`make test` em `8590e4a`: gcc SAN=1, clang-19 SAN=1 e gcc `-m32`, todos exit 0. gcc SAN=1: codec 136685, core 1201619, TCP 613, falhas TCP 362, oráculo 155, **wdiag 287** (era 236), guardas 213, simulação **240** (era 206). `-m32`: wdiag 286, simulação 240. Os testes de ponta a ponta incluem, na chamada 10, as seis alterações de L2 (cópia de 002 sobre 001, remoção das linhas DIAG, truncamento, corrupção, remoção, troca), o formatador falho da auditoria exportado ao script (`export -f sed`: uma chamada, nenhum registro pela metade) e a alteração de estado na chamada 5 (cinco chamadas, cinco registros, o quinto mostrando a mudança). Nenhum produz "ten complete records verified" nem "11 passed".

## Mutações (classificação corrigida conforme a auditoria)

Cada mutante foi aplicado em cópia temporária com conferência de carregamento (o diff tem as linhas esperadas) e a suíte `test_wdiag` rodada. Todos os abaixo agora fazem a suíte falhar: releitura do temporário por hash (com injeção de corrupção no primeiro hash lido da entrada padrão e no hash do arquivo), hash do arquivo concluído, comparação da janela, comparação do bloco DIAG, releitura independente da janela, hash lembrado por sequência, caso repetido, estado alterado como estrutural (testado também sem comando de pós-condição) e a remoção do DIAG prévio. Esta última **estava mal classificada** em K: o mutante é carregado e é distinguível, com `rc 125` no lugar do `rc 0` na injeção do `mktemp` que cria um `diag` obsoleto (seguro: nenhum falso passe). Continuam sem teste que os distinga, e por razão declarada: (a) fid diferente entre fragmentos, redundante com a ambiguidade de múltiplos opens, só melhora a explicação; (b) verificar `${#REC_NAME[@]} == n`, redundante com a verificação por sequência logo abaixo; (c) o status do filtro da janela, redundante com a comparação com o laço independente, que reprova o mesmo caso. Não ampliei o escopo para zerar a métrica.

## CI

SHA `8590e4aa8efcc1719b298a2b6297152d9eb85eb6`, run [49663098426](https://github.com/maujabur/embedded-9p/actions/runs/49663098426): **verde** nos quatro jobs (gcc e clang com sanitizers, 32 bits, Cortex-M). O commit do relatório inclui só este arquivo e um comentário de `shellcheck` em `tests/test_wdiag.sh` (SC2218: a suíte define funções-sombra de `sed`), conferido na CI própria.

## Limites

Nada foi observado contra v9fs real; um open atribuível, a segmentação da recusa, o momento do clunk e a propagação de erro seguem sendo hipóteses experimentais (ver K). O intervalo entre verificação e uso exige bancada exclusiva. Memória dos hashes protege contra substituição por outro processo ou por falha parcial, não contra um processo com o mesmo controle do shell.

## Próxima ação

Revisão independente do SHA acima. O roteiro interativo segue bloqueado até SHA liberado por 005, CI verde, autorização expressa de 00i e revalidação; D007 não cobre esta fase. Aguardo despacho; não integro à main.

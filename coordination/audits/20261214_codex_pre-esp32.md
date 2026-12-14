# Auditoria técnica independente — embedded-9p

**Destinatários:** 005 — Coordenação técnica e 00i — Direção  
**Referência:** `e2866fcbd0a876466fcd0915b383d467001b0ff8`  
**Data:** 14/12/2026  
**Modalidade:** auditoria estática independente, documental e experimental indireta.

## 1. Parecer executivo

**Recomendo a aprovação condicional do início da integração com ESP-IDF.**

O projeto apresenta uma arquitetura adequada para um servidor 9P embarcado, com separação satisfatória entre protocolo, transporte e recursos. O núcleo merece ser preservado e evoluído.

Entretanto, encontrei defeitos concretos, lacunas de portabilidade e pressupostos que precisam ser resolvidos antes de considerar a implementação apropriada para operação contínua no ESP32-S3.

O principal risco está na transposição direta das práticas atuais de armazenamento de sessões e gerenciamento TCP para o ambiente embarcado.

| Avaliação | Parecer |
|---|---|
| Arquitetura geral | Favorável |
| Núcleo 9P2000 | Favorável com ressalvas |
| Segurança de memória | Requer correções |
| Ciclo de vida dos FIDs | Satisfatório no modelo síncrono |
| Semântica dos recursos | Requer esclarecimentos e correções |
| Transporte POSIX | Requer correções |
| Interoperabilidade Linux | Evidência experimental relevante |
| Integração ESP-IDF | Aprovação condicional |
| Operação contínua em hardware | Ainda não aprovada |
| Exposição a redes não confiáveis | Não aprovada |

### Resumo dos achados

| Classificação | Quantidade |
|---|---:|
| Bloqueadores condicionais da integração | 3 |
| Correções recomendadas | 10 |
| Melhorias futuras | 4 |
| **Total** | **17** |

Não identifiquei uma vulnerabilidade crítica demonstrada de corrupção de memória remotamente explorável no núcleo examinado. Isso não constitui certificação de ausência de vulnerabilidades.

---

## 2. Estado do repositório e independência

### 2.1. Referência confirmada

| Item | Resultado |
|---|---|
| Branch | `main` |
| HEAD | `e2866fcbd0a876466fcd0915b383d467001b0ff8` |
| `origin/main` local | Mesmo commit |
| `main` consultado no GitHub | Mesmo commit |
| Árvore de trabalho inicial | Limpa |
| Árvore de trabalho final | Limpa |
| CI do push consultado | Sucesso |
| Divergências | Nenhuma |

Commit auditado no [GitHub](https://github.com/maujabur/embedded-9p/commit/e2866fcbd0a876466fcd0915b383d467001b0ff8).

### 2.2. Método

A auditoria incluiu:

- Leitura do `AGENTS.md`, README, issues e documentação técnica.
- Inspeção do codec, núcleo, transporte, provedor sintético e testes.
- Confrontação com a especificação independente do 9P2000.
- Avaliação dos caminhos de erro, alocação, desconexão e recuperação.
- Comparação dos registros experimentais com as conclusões documentadas.
- Verificação sintática com GCC 14.2.0, C99, `-Wall -Wextra -Wpedantic`, sem diagnósticos.

Foram consideradas as cinco issues existentes, incluindo os objetivos de P0 a P4.

### 2.3. Limitações

Não executei testes que exigissem geração de artefatos no repositório, operações privilegiadas, montagem v9fs, injeção de perdas de rede ou acesso à bancada.

Consequentemente:

- Os defeitos classificados como confirmados foram estabelecidos pela análise dos caminhos de código.
- Os resultados experimentais existentes foram auditados documentalmente.
- Não reproduzi os ensaios de Linux ou hardware nesta missão.
- Não executei novamente os sanitizadores.

Nenhuma alteração, instalação, operação privilegiada, branch, commit ou pull request foi realizada.

---

# 3. Bloqueadores condicionais da integração ESP32

Estes achados devem ser resolvidos antes de aprovar uma implementação embarcada que dependa dos respectivos mecanismos. O desenvolvimento preliminar do adaptador pode começar em paralelo à sua resolução.

## B01 — Armazenamento estático das sessões apresenta comportamento indefinido em C

**Gravidade:** alta  
**Natureza:** defeito confirmado de portabilidade.

**Localização**

- `include/e9p/e9p.h:185–215`
- `src/e9p_core.c:148–176`
- `tests/test_core.c:179–184`

**Evidência**

A macro pública de armazenamento estático declara um vetor de `uint64_t`.

```c
#define E9P_SESSION_STORAGE(name, max_fids) \
    static uint64_t name[(E9P_SESSION_MEM(max_fids) + 7u) / 8u]
```

Posteriormente, o núcleo interpreta esse armazenamento como objetos de tipos diferentes.

```c
s = (e9p_session *)mem;
s->fids = (e9p_fid *)((uint8_t *)mem + sizeof(e9p_session));
```

O alinhamento do endereço não resolve as regras de tipo efetivo da linguagem C.

Um vetor declarado como `uint64_t[]` possui tipo declarado. Acessá-lo como estruturas incompatíveis pode violar as regras de aliasing da linguagem.

Referência independente: [ISO C, documento N1570, seção 6.5, parágrafos 6 e 7](https://www.open-std.org/jtc1/sc22/wg14/www/docs/n1570.pdf).

Existe também uma hipótese adicional de que qualquer vetor de `uint64_t` terá alinhamento de oito bytes, o que não é garantido universalmente.

**Cenário de manifestação**

O adaptador ESP-IDF utiliza a macro recomendada para evitar alocações dinâmicas. Uma alteração de compilador, otimização ou LTO permite transformações incompatíveis com a interpretação pretendida da memória.

**Impacto**

- Comportamento dependente do compilador.
- Possíveis erros difíceis de reproduzir.
- Fragilidade da promessa de portabilidade.
- Falsa confiança proporcionada pelos testes que empregam o mesmo mecanismo.

Não observei uma falha concreta em Xtensa. O defeito está na garantia oferecida pela linguagem.

**Recomendação**

Revisar a interface de armazenamento para permitir objetos efetivamente tipados, por exemplo, uma sessão e uma tabela de FIDs declaradas com seus tipos reais.

Avaliar separadamente memória obtida de alocador e armazenamento estático.

Submeter a solução a testes com otimizações e LTO nos compiladores relevantes.

**Decisão necessária de 005:** aprovar uma revisão da interface pública antes de consolidar o uso embarcado.

---

## B02 — Orçamento de pilha insuficientemente fundamentado para o adaptador

**Gravidade:** alta  
**Natureza:** risco potencial de integração.

**Localização**

- `docs/memory.md:49–70`
- `docs/esp-idf-handoff.md:60–66`
- `src/e9p_core.c:356–364, 653–659`
- `src/posix/e9p_tcp.c:207–242`
- `include/e9p/e9p_tcp.h:28–36`

**Evidência**

O projeto registra um frame de 896 bytes para `e9p_session_handle()` em Xtensa e estima aproximadamente 1,1 KiB com chamadas auxiliares.

A recomendação preliminar de pilha é de pelo menos 2 KiB, acrescida das necessidades do provedor.

Entretanto, o transporte contém uma variável automática relevante.

```c
e9p_tcp_conn_info info[E9P_TCP_MAX_CONNS];
```

O limite compilado é 16 conexões, independentemente do número configurado em execução.

Cada entrada inclui um endereço de socket completo. O custo depende da ABI e das estruturas de rede da plataforma.

Esse caminho pode representar vários quilobytes no host, mesmo com uma única conexão configurada.

O caminho de admissão e o caminho do handler não precisam estar simultaneamente na pilha para que o problema exista. É necessário dimensionar pelo maior caminho completo da tarefa.

**Cenário de manifestação**

A implementação ESP-IDF replica a estratégia POSIX e ativa uma política de admissão personalizada, logging ou um provedor com formatação de texto.

**Impacto**

- Estouro de pilha FreeRTOS.
- Reset ou corrupção de estado.
- Falhas dependentes da carga e das opções de compilação.

**Recomendação**

- Não transportar automaticamente os vetores automáticos do POSIX.
- Dimensionar estruturas conforme o perfil embarcado.
- Medir a pilha completa da tarefa, incluindo lwIP, logging e callbacks.
- Registrar o menor espaço livre observado durante ensaios de pressão.
- Estabelecer uma margem explícita antes de reduzir a pilha.

A estimativa atual é útil para o núcleo, mas não estabelece a pilha necessária para o servidor completo.

---

## B03 — Uma conexão TCP sem negociação pode monopolizar o servidor indefinidamente

**Gravidade:** alta  
**Natureza:** comportamento confirmado e risco de disponibilidade.

**Localização**

- `src/posix/e9p_tcp.c:124–139`
- `src/posix/e9p_tcp.c:162–181`
- `src/posix/e9p_tcp.c:337–375`
- `src/posix/e9p_tcp.c:586–599`
- `docs/transport.md:15–20, 52–53`
- `docs/esp-idf-handoff.md:26–39, 60–64`

**Evidência**

O timeout de recepção começa somente depois que algum byte é recebido.

```c
if (c->rx_have == 0)
    c->t_frame_start = now;
```

Uma conexão aceita que nunca envia o primeiro byte permanece com `t_frame_start == 0`.

O keepalive TCP pode continuar funcionando normalmente quando o cliente mantém a conexão aberta.

O perfil recomendado para o ESP32 possui uma única conexão ativa.

**Cenário de manifestação**

Uma aplicação legítima estabelece TCP, permanece travada antes de enviar `Tversion` e conserva a conexão. Uma montagem Linux posterior encontra o servidor ocupado.

**Impacto**

Indisponibilidade indefinida do serviço, mesmo com rede e firmware funcionando corretamente.

**Hipótese incorreta compartilhada**

A justificativa de que uma montagem Linux pode permanecer ociosa por muito tempo é válida. Aplicar a mesma política a uma conexão que ainda não estabeleceu uma sessão 9P introduz uma lacuna.

Os testes de ociosidade não distinguem satisfatoriamente esses estados.

**Recomendação**

Separar os estados:

1. TCP aceito, aguardando negociação.
2. Versão negociada, aguardando estabelecimento de recurso.
3. Sessão estabelecida.
4. Quadro parcial.
5. Resposta pendente.

Definir um prazo configurável para negociação inicial, preservando a ociosidade legítima das montagens estabelecidas.

Considerar também um limite absoluto para a fase inicial, evitando que renegociações sucessivas reiniciem indefinidamente o prazo.

---

# 4. Correções recomendadas

## C01 — Falha de alocação pode fechar o descritor zero do processo

**Gravidade:** alta  
**Natureza:** defeito confirmado.

**Localização**

- `src/posix/e9p_tcp.c:429–447`
- `src/posix/e9p_tcp.c:489–493`
- `src/posix/e9p_tcp.c:624–646`

**Evidência**

A tabela de conexões é obtida por `calloc()`.

```c
s->c = calloc(cfg->max_conns, sizeof *s->c);
s->w = calloc(...);
s->pfd = calloc(...);
```

A inicialização de `fd = -1` ocorre somente após a verificação de sucesso das três alocações.

Se a primeira alocação funcionar e uma das seguintes falhar, os descritores da tabela permanecem zerados.

A destruição interpreta `fd >= 0` como conexão válida.

**Cenário**

Falha de memória durante a criação do servidor.

**Impacto**

- Fechamento acidental de `stdin` ou de outro recurso associado ao descritor zero.
- Decremento indevido dos contadores de conexões.
- Possível fechamento de recursos alheios em aplicações integradas.

**Recomendação**

Inicializar imediatamente os descritores inválidos após a alocação da tabela ou controlar explicitamente quais elementos foram inicializados.

Adicionar testes de falha determinística em cada alocação.

Este defeito merece correção no POSIX antes da reutilização de sua lógica.

---

## C02 — O timeout de quadro pode ser contornado pela ordem de processamento

**Gravidade:** média  
**Natureza:** defeito confirmado de temporização.

**Localização**

- `src/posix/e9p_tcp.c:337–385`
- `src/posix/e9p_tcp.c:545–599`
- `tests/test_tcp.c:421–429`
- `include/e9p/e9p_tcp.h:66`

**Evidência**

O transporte processa os eventos de leitura antes de verificar os prazos expirados.

Quando um quadro é completado, o código executa o núcleo e depois limpa:

```c
c->t_frame_start = 0;
```

Se o restante do quadro estiver disponível quando o loop voltar a executar, o quadro atrasado pode ser processado antes da verificação de timeout.

**Cenário**

O loop sofre atraso de escalonamento ou permanece ocupado com outros eventos. O restante de uma requisição chega depois do prazo configurado e antes do próximo processamento.

**Impacto**

Um comando pode ser aceito após o prazo declarado.

Em recursos físicos, essa diferença precisa ser considerada na política de validade dos comandos.

**Recomendação**

Verificar o prazo antes do despacho do quadro completo e especificar a tolerância de escalonamento.

Adicionar um teste de conclusão tardia, complementando o teste atual de quadro abandonado.

---

## C03 — A retirada de conexões pendentes não possui orçamento de trabalho

**Gravidade:** média  
**Natureza:** risco potencial de disponibilidade.

**Localização**

- `src/posix/e9p_tcp.c:19–20`
- `src/posix/e9p_tcp.c:262–289`
- `src/posix/e9p_tcp.c:550–555`

**Evidência**

O atendimento de quadros possui um limite de 16 por rodada. A aceitação de conexões usa um laço sem orçamento explícito.

```c
for (;;) {
    int fd = accept4(...);
    ...
}
```

A saída depende de a fila de aceitação ficar vazia ou ocorrer erro.

**Cenário**

Uma sequência contínua de novas conexões compete com uma sessão já estabelecida.

**Impacto**

Atraso no atendimento de clientes ativos, verificação de prazos e processamento das outras atividades do firmware.

**Recomendação**

Definir um orçamento de aceitações por rodada e medir a maior latência de atendimento sob pressão de conexões.

---

## C04 — Falhas em opções de socket são ignoradas

**Gravidade:** média  
**Natureza:** defeito confirmado de observabilidade e configuração.

**Localização**

- `src/posix/e9p_tcp.c:97–120`
- `src/posix/e9p_tcp.c:478`
- `docs/transport.md:82–96, 113–118`

**Evidência**

As chamadas `setsockopt()` relativas a keepalive, temporizações e buffers não têm seus resultados examinados.

**Cenário**

Uma opção é recusada, indisponível ou utiliza valores incompatíveis com a plataforma.

**Impacto**

O servidor pode operar com política de recuperação diferente da configurada, sem informar a aplicação.

Isso merece atenção especial no lwIP, cuja disponibilidade de opções depende da versão e configuração.

A documentação da Espressif descreve as opções de keepalive e suas unidades no [guia oficial lwIP para ESP32-S3](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/lwip.html).

**Recomendação**

Classificar opções como obrigatórias ou opcionais, verificar os retornos e registrar a configuração efetivamente aplicada.

---

## C05 — Leitura do último `stat` de diretório pode ser comprometida após erro de reinício

**Gravidade:** média  
**Natureza:** comportamento confirmado com contrato incompleto.

**Localização**

- `src/e9p_core.c:472–505`
- `docs/semantics.md:37`

**Evidência**

Uma leitura no offset zero imediatamente modifica o cursor do FID.

```c
f->dir_idx = 1;
f->dir_off = 0;
```

A tentativa de codificação ocorre posteriormente.

Caso `count` seja insuficiente para a primeira entrada, a função retorna erro, mas o cursor anterior já foi descartado.

**Cenário**

1. O cliente lê parte de um diretório.
2. Solicita nova leitura no offset zero com espaço insuficiente.
3. Recebe `Rerror`.
4. Tenta continuar a sequência anterior.

A continuação pode receber `bad offset in directory read`.

**Impacto**

Recuperação inconsistente depois de uma leitura recusada.

**Recomendação**

Calcular o novo cursor localmente e confirmar seu valor após o sucesso da operação.

A especificação impõe restrições à sequência dos offsets de diretório. A preservação após erro deve ser definida explicitamente pelo projeto. Ver [read(9P)](https://9fans.github.io/plan9port/man/man9/read.html).

---

## C06 — Escrita de zero bytes pode alterar o comprimento de `scratch`

**Gravidade:** média  
**Natureza:** comportamento confirmado e provável defeito semântico.

**Localização**

- `examples/synth.c:129–142`
- `include/e9p/e9p.h:130–134`
- `docs/semantics.md:67–74`

**Evidência**

O provedor executa o preenchimento da lacuna e atualiza o comprimento mesmo quando `count == 0`.

Para um recurso de comprimento 3, uma escrita de zero bytes no offset 100 pode resultar em comprimento 100.

**Impacto**

Um cliente consegue modificar o estado do conteúdo finito sem fornecer dados.

**Hipótese compartilhada**

A regra documentada de que o comprimento deve atingir pelo menos `off + n` não estabelece uma exceção para `n == 0`. Desse modo, a documentação pode legitimar inadvertidamente o comportamento.

**Recomendação**

Definir explicitamente a semântica de escrita vazia por classe de recurso.

Para armazenamento finito convencional, recomendo que a operação não altere conteúdo nem comprimento.

O núcleo pode continuar entregando escritas vazias aos provedores que deliberadamente precisem delas.

---

## C07 — `OTRUNC` e `Twstat` possuem caminhos independentes que podem divergir

**Gravidade:** média  
**Natureza:** risco confirmado na interface pública.

**Localização**

- `src/e9p_core.c:417–467, 616–649`
- `include/e9p/e9p.h:133–153`
- `examples/synth.c:152–158, 193–205`
- `docs/semantics.md:115–123`
- `tests/test_tcp.c:648–703`

**Evidência**

O truncamento solicitado em `Topen` depende do callback `open`.

O truncamento solicitado em `Twstat` depende do callback `truncate`.

Um provedor pode implementar corretamente `truncate` e omitir `open`, recebendo sucesso em `Topen|OTRUNC` sem alteração do conteúdo.

O provedor sintético trata ambos os caminhos. A garantia não está centralizada no núcleo.

A especificação determina truncamento quando `OTRUNC` é solicitado em arquivo normal com permissão adequada. Ver [open(9P)](https://9fans.github.io/plan9port/man/man9/open.html).

**Cenário**

Um provedor passa por todos os testes Linux observados e posteriormente é utilizado por um cliente 9P independente.

**Impacto**

Semântica diferente conforme o cliente utilizado.

**Recomendação**

Definir uma única política de truncamento ou validar explicitamente a consistência dos dois callbacks.

Preservar a distinção entre conteúdo finito e recursos de comando.

Esta alteração exige atenção à atomicidade de abertura e truncamento.

---

## C08 — Validação de strings 9P não verifica UTF-8

**Gravidade:** baixa a média  
**Natureza:** desvio confirmado de conformidade estrita.

**Localização**

- `src/e9p_codec.c:101–117`
- `src/e9p_codec.c:434–449`
- `src/e9p_core.c:56–68, 159–160`

**Evidência**

O codec verifica comprimento, disponibilidade de bytes e presença de NUL.

Os nomes do provedor recebem verificações adicionais, mas não há validação de codificação UTF-8.

O formato 9P especifica strings textuais como sequências Unicode codificadas em UTF-8. Ver [intro(9P)](https://9fans.github.io/plan9port/man/man9/intro.html).

**Cenário**

Um provedor fornece um nome com sequência UTF-8 inválida, que pode aparecer em `Rstat` e na listagem de diretórios.

**Impacto**

Incompatibilidade potencial com clientes independentes e inconsistências de representação.

**Recomendação**

Adotar uma política explícita:

- UTF-8 validado para interoperabilidade geral.
- Ou subconjunto ASCII documentado para os recursos do primeiro produto.

A ausência de validação não demonstrou corrupção de memória.

---

## C09 — Negação de `INT_MIN` em `e9p_err_text`

**Gravidade:** baixa  
**Natureza:** defeito confirmado de aritmética.

**Localização**

- `src/e9p_core.c:45–51`
- `include/e9p/e9p.h:86–88`

**Evidência**

```c
if (code < 0)
    code = -code;
```

O resultado matemático de `-INT_MIN` não é representável pelo mesmo tipo inteiro assinado.

A função pública promete retornar o texto de erro genérico para valores desconhecidos.

**Cenário**

Um provedor defeituoso retorna `INT32_MIN`, ou um consumidor chama diretamente a API com `INT_MIN`.

**Impacto**

Comportamento indefinido em um caminho de tratamento de erros.

Não identifiquei uma forma direta de um cliente 9P produzir esse valor com o provedor sintético.

**Recomendação**

Validar o intervalo antes da negação e acrescentar testes dos extremos inteiros.

---

## C10 — Os testes de recusa podem aceitar falhas pelas razões erradas

**Gravidade:** média  
**Natureza:** defeito confirmado no oráculo de testes.

**Localização**

- `tests/mount_smoke.sh:44–52`
- `tests/mount_smoke.sh:142, 153, 175–191`

**Evidência**

A função `refuse()` aceita qualquer término sem sucesso.

A função auxiliar `run()` aplica `timeout 30`.

Assim, a recusa esperada pode ser registrada como sucesso quando o comando:

- Expira por timeout.
- Perde a conexão.
- Falha por indisponibilidade do servidor.
- Encontra erro local de execução.
- Recebe uma categoria incorreta de erro.

**Impacto**

A contagem de testes aprovados pode superestimar a correção da implementação.

Os registros contendo mensagens de erro específicas continuam sendo evidência útil para as execuções documentadas.

**Recomendação**

Usar verificações de `errno`, preferencialmente por operações diretas da API do sistema.

Distinguir:

| Operação | Resultado esperado típico |
|---|---|
| Arquivo inexistente | `ENOENT` |
| Acesso proibido | `EACCES` ou erro intencionalmente mapeado |
| Conteúdo inválido | `EINVAL` |
| Capacidade esgotada | `ENOSPC` |
| Timeout | Falha do teste |
| Desconexão inesperada | Falha do teste |

Após cada recusa relevante, verificar que a sessão permanece funcional e o estado anterior foi preservado.

---

# 5. Melhorias futuras

## M01 — Reforçar a independência dos testes de protocolo

**Gravidade:** média  
**Natureza:** lacuna de verificação.

**Localização**

- `tests/test_core.c:179–208, 1120`
- `tests/test_codec.c:571–652`
- `tests/test_tcp.c:648–703`

**Evidência**

Parte dos testes do núcleo utiliza o próprio codec do projeto para gerar solicitações e interpretar respostas.

Há vetores binários independentes, testes de mutação e construção manual de mensagens TCP. Sua existência reduz significativamente o problema, mas não elimina a dependência compartilhada.

**Impacto**

Erros simétricos de codificação e decodificação podem sobreviver a parte da suíte.

**Recomendação**

Acrescentar:

- Mensagens provenientes de uma implementação externa.
- Comparação diferencial com outro servidor ou cliente 9P.
- Capturas de tráfego Linux transformadas em vetores permanentes.
- Sequências independentes com verificações dos efeitos sobre os FIDs.
- Mutantes deliberados de semântica, além de mutações de bytes.

---

## M02 — Definir formalmente a semântica dos comandos de hardware

**Gravidade:** média, podendo aumentar conforme o recurso físico.  
**Natureza:** risco de reutilização.

**Localização**

- `examples/synth.c:116–128`
- `docs/esp-idf-handoff.md:68–82`
- `include/e9p/e9p.h:130–139`

**Evidência**

O LED sintético aceita valores válidos independentemente do offset.

Há uma política documentada de validação e preservação de interlocks, porém o exemplo deixa em aberto questões relevantes para recursos físicos.

**Cenário**

Um provedor futuro adapta o modelo do LED para uma operação que tenha efeitos cumulativos ou não idempotentes.

**Impacto**

Repetição ou interpretação ambígua de comandos após falhas de comunicação.

**Recomendação**

Definir por recurso:

- Offsets aceitos.
- Comprimento máximo.
- Gramática exata.
- Tratamento de comandos repetidos.
- Estado solicitado e estado observado.
- Semântica de confirmação.
- Comportamento durante indisponibilidade do dispositivo.

O LED sintético pode permanecer simples. Sua política precisa ser apresentada como específica daquele recurso.

---

## M03 — Preparar o provedor para estado por abertura e operações pendentes

**Gravidade:** média  
**Natureza:** limitação arquitetural conhecida.

**Localização**

- `include/e9p/e9p.h:120–173`
- `src/e9p_core.c:128–146, 693–695`
- `docs/architecture.md:17–23`

**Evidência**

Os callbacks recebem essencialmente o contexto compartilhado e a identidade do nó.

O provedor não recebe uma identidade própria da abertura ou um armazenamento específico por FID.

O modelo atual atende recursos síncronos simples.

**Impacto futuro**

Dificuldade para implementar corretamente:

- Snapshots por abertura.
- Filas independentes de eventos.
- Assinaturas.
- Cancelamento individual.
- Liberação de recursos específicos de cada abertura.

**Recomendação**

Planejar a evolução da interface antes de introduzir `/events`.

Manter `max_pending == 0` até que estejam definidos propriedade dos buffers, tags pendentes, cancelamento, desconexão e ordenação entre `Rflush` e respostas originais.

---

## M04 — Melhorar a rastreabilidade dos experimentos

**Gravidade:** baixa  
**Natureza:** deficiência documental.

**Localização**

- `tests/mount_smoke.sh:31–37, 127–132`
- `docs/results/functional-esp-profile.txt:4–10, 61–63`
- `docs/linux-mount.md:84–92, 127–139`

**Evidência**

O registro do perfil ESP informa corretamente que o cliente solicitou 8192 e negociou 4096.

Entretanto, a medição de quadros produz:

```text
1 MiB cat took 261 Tread frames (msize=8192)
```

O script imprime o valor solicitado pelo cliente, mesmo quando o valor efetivo é outro.

**Impacto**

Leitores que utilizem somente a linha de desempenho podem atribuir a medição ao perfil errado.

**Recomendação**

Registrar separadamente:

```text
client_requested_msize
server_max_msize
negotiated_msize
```

Associar também SHA completo, configuração, versão das ferramentas e opções efetivamente aplicadas.

A conclusão principal da documentação sobre 4096 permanece coerente com a montagem registrada.

---

# 6. Avaliação específica de conformidade 9P2000

## 6.1. Pontos tecnicamente satisfatórios

| Elemento | Avaliação |
|---|---|
| Codificação little-endian | Adequada nos caminhos examinados |
| Limite de quadros | Verificações explícitas |
| Comprimentos de strings | Verificados antes do consumo |
| NUL em strings | Rejeitado |
| `Twrite.count` | Comparado com o restante efetivo do quadro |
| `Twalk` | Limite e tratamento de caminhada parcial adequados |
| `newfid` após caminhada parcial | Corretamente não estabelecido |
| `Tremove` recusado | Libera o FID |
| Leitura de diretório | Utiliza entradas `stat` completas |
| `Rstat` e `Twstat` | Verificação dos comprimentos internos e externos |
| Renegociação válida | Libera recursos da sessão anterior |
| `Tflush` síncrono | Compatível com ausência de operações pendentes |
| QID | Identidade estável para árvore imutável |

Particularmente positivas são as verificações de tamanhos aninhados no codec e a distinção entre erro recuperável de mensagem e perda de enquadramento TCP.

## 6.2. Desvios e limitações

### Tags

`src/e9p_core.c:685–705` aceita `Tversion` com tag diferente de `NOTAG`, conforme documentado.

A especificação recomenda `NOTAG` para negociação. A flexibilidade atual não foi classificada como defeito grave. Ver [version(9P)](https://9fans.github.io/plan9port/man/man9/version.html).

Quando houver operações concorrentes, a política de tags deverá ser ampliada.

### `OEXEC`

`src/e9p_core.c:438–460` permite abertura com permissão de execução, mas não concede leitura por meio do FID correspondente.

Recomendo confrontar esse comportamento com um cliente Plan 9 independente antes de declarar conformidade completa de execução.

Não classifiquei essa questão como defeito confirmado, pois a utilização atual concentra-se em recursos sintéticos e Linux.

### Permissões

A interpretação exclusiva dos bits de outros usuários é deliberada e documentada.

Trata-se de um modelo de identidade única. Um nome transmitido em `Tattach` não estabelece uma identidade autenticada.

### `qid.version`

O valor zero é consistente com a estratégia de recursos dinâmicos e acesso sem cache.

A reutilização com conteúdo persistente ou outras políticas de cache exigirá revisão.

---

# 7. Segurança de memória e ciclo de vida

## 7.1. Análise aritmética

A implementação apresenta decisões corretas relevantes:

- Uso de capacidade restante no escritor.
- Verificação de disponibilidade antes das leituras.
- Comparação dos comprimentos declarados com o quadro efetivo.
- Limitação do tamanho máximo antes do processamento.
- Validação de offsets antes da conversão em índices no provedor sintético.
- Limitação da quantidade de FIDs.

Por exemplo, em `src/e9p_codec.c:384–395`:

```c
if (k > w->cap - w->pos)
```

A estratégia evita depender de uma soma potencialmente excedente.

No modelo atual, não identifiquei transbordamento demonstrado nos cálculos de tamanho de quadro, cursor de diretório ou dimensionamento da tabela de FIDs para os alvos de 32 e 64 bits considerados.

A ressalva principal permanece B01.

## 7.2. Responsabilidade do provedor

Em `src/e9p_core.c:532–539`, o núcleo verifica se o retorno do provedor excede o tamanho solicitado.

Essa verificação consegue detectar um retorno inválido.

Ela não consegue desfazer uma escrita do provedor que já ultrapassou o buffer recebido.

Portanto, os provedores integram a base de código confiável do firmware. Precisam de revisão e testes próprios.

## 7.3. FIDs e desconexão

O caminho normal de liberação apresenta boa organização.

| Evento | Comportamento identificado |
|---|---|
| `Tclunk` | Libera entrada e executa callback aplicável |
| `Tremove` recusado | Libera FID |
| `Tversion` válido | Reinicializa sessão |
| Encerramento TCP | Executa `e9p_session_reset` |
| Destruição do servidor | Libera conexões inicializadas |
| Abertura recusada | Não transforma FID em aberto |
| Caminhada parcial | Preserva estado anterior |
| Tabela cheia | Retorna erro sem sobrescrever entrada |

Não encontrei vazamento determinístico de FID no ciclo síncrono examinado.

A exceção relevante é a inicialização parcial do transporte descrita em C01.

---

# 8. Transporte, concorrência e recuperação

A estratégia de uma tarefa com processamento serial é apropriada para a primeira integração.

Ela simplifica:

- Propriedade dos buffers.
- Ordenação das operações.
- Exclusão entre solicitações da mesma sessão.
- Recuperação de memória.
- Ausência de mutexes no núcleo.

A premissa essencial é que todos os callbacks tenham duração limitada.

## 8.1. Níveis de falha

É necessário preservar a distinção entre os seguintes mecanismos.

| Condição | Mecanismo relevante |
|---|---|
| TCP estabelecido sem negociação | Prazo inicial ainda ausente |
| Quadro incompleto | Timeout de quadro |
| Buffer de envio sem progresso | Timeout de envio |
| Dados enviados e não reconhecidos | Retransmissão TCP |
| Cliente desaparecido com conexão ociosa | Keepalive |
| Tarefa do servidor congelada | Supervisão da tarefa |
| Hardware sem resposta | Política do provedor |
| Montagem Linux obsoleta | Procedimento operacional de recuperação |

Uma única temporização não resolve todas essas condições.

## 8.2. Concorrência no ESP-IDF

A independência das sessões do núcleo não implica segurança automática do contexto compartilhado do provedor.

Quando GPIO, MQTT e 9P coexistirem, recomendo:

- Definição inequívoca de quem possui o estado.
- Serialização das alterações.
- Leitura consistente do estado observado.
- Filas limitadas quando houver comunicação entre tarefas.
- Política explícita para saturação.
- Ausência de referências persistentes aos buffers RX e TX.

Não há necessidade demonstrada de acrescentar concorrência interna ao núcleo na etapa P2.

---

# 9. Auditoria dos resultados experimentais

## 9.1. Coerência dos registros

| Resultado | Evidência encontrada | Parecer |
|---|---|---|
| Perfil ESP com negociação de 4096 | `functional-esp-profile.txt:6–10` | Confirmado documentalmente |
| Perfil com 64 FIDs | `functional-64fids.txt:122–144` | Coerente |
| 56 aberturas simultâneas | Falha no descritor 57 | Coerente para o ensaio |
| 66 testes funcionais aprovados | `functional-64fids.txt:144` | Registro existente, ressalva C10 |
| 29 testes com comprimento habilitado | `length-on.txt:54` | Registro existente |
| Perda silenciosa por 973,6 s | `netns-run1-S1-S4.txt:21` | Coerente |
| Espera do cliente por 959,7 s | `netns-S6.txt:10` | Coerente |
| Processo congelado por 60 s | `netns-S5.txt:6–9` | Coerente |

O ensaio mais importante para a integração é a perda silenciosa com dados não reconhecidos.

A documentação reconhece corretamente que keepalive não resolve sozinho essa condição e que os resultados Linux não podem ser transferidos diretamente ao lwIP.

## 9.2. Limitações das conclusões

### Quantidade de FIDs

Os 56 descritores observados com 64 FIDs representam um resultado experimental específico.

Não existe garantia de que toda montagem Linux conservará exatamente oito FIDs para operações internas.

**Recomendação:** tratar 64 como perfil inicial fundamentado, sujeito a nova medição.

### Ausência de timeout do cliente

O ensaio com servidor congelado demonstra bloqueio durante o intervalo observado.

A conclusão operacional de risco de espera prolongada é correta. A afirmação absoluta de espera infinita exige fundamentação adicional por análise do caminho do kernel e das condições de interrupção.

### Tempos de recuperação

Os resultados de aproximadamente 16 minutos são relevantes para planejamento.

A própria documentação registra que algumas dessas medições são execuções únicas. Não constituem limites máximos universais nem distribuições estatísticas.

### Versões dos artefatos

Os resultados funcionais relevantes foram obtidos em commits anteriores, incluindo `48d7300` e `cf2127f`.

A comparação com a referência auditada mostra alterações posteriores.

Não encontrei evidência de que essas mudanças invalidem automaticamente as conclusões, mas os registros não estabelecem uma reprodução integral de todos os experimentos sobre `e2866fc`.

---

# 10. Avaliação do orçamento de memória ESP32-S3

O perfil proposto é razoável como ponto de partida.

## Memória calculada

| Componente | Perfil 64 FIDs | Perfil 32 FIDs |
|---|---:|---:|
| RX | 4096 B | 4096 B |
| TX | 4096 B | 4096 B |
| Sessão e FIDs | 1052 B | 540 B |
| **Subtotal** | **9244 B** | **8732 B** |
| Total em KiB | 9,03 | 8,53 |

Diferença de 512 bytes.

A economia obtida pela redução de 64 para 32 FIDs parece pequena diante da perda de capacidade observada no Linux.

**Recomendo manter inicialmente 64 FIDs.**

O subtotal não inclui:

- Pilha FreeRTOS.
- Estruturas do adaptador.
- Buffers e filas lwIP.
- Estruturas TCP/IP.
- Wi-Fi.
- Conexão em espera.
- Backlog.
- Provedor de recursos.
- Logging.
- Fragmentação de heap.

Não há evidência suficiente para declarar o consumo total do servidor integrado.

A continuidade do requisito de funcionamento básico sem PSRAM está correta.

---

# 11. Adequação para reutilização

## Aspectos favoráveis

- Núcleo independente de ESP-IDF e POSIX.
- Ausência de alocação dinâmica interna no protocolo.
- Limites definidos por configuração.
- Árvore de recursos declarativa.
- Separação entre identidade 9P e identificador da aplicação.
- Interface síncrona simples.
- Codificação diretamente nos buffers fornecidos.
- Política de transporte externa ao núcleo.

Essas decisões tornam o projeto adequado como base para outros sistemas embarcados.

## Aspectos que limitam sua reutilização atual

| Limitação | Consequência |
|---|---|
| Armazenamento estático por conversão de tipos | Portabilidade |
| Ausência de identidade por abertura no provedor | Eventos e snapshots |
| Truncamento dividido entre callbacks | Semântica inconsistente |
| Tabela estática com pesquisa linear | Escalabilidade |
| Verificação de nomes duplicados quadrática | Inicialização de árvores grandes |
| Modelo único de permissões | Aplicações multiusuário |
| Ausência de operações pendentes | Recursos bloqueantes |
| Ausência de autenticação | Restrição de implantação |

A pesquisa linear e a validação quadrática são aceitáveis para as pequenas árvores inicialmente propostas. Não recomendo introduzir tabelas hash ou alocadores complexos neste momento.

A arquitetura deve continuar simples enquanto as medições não justificarem maior complexidade.

---

# 12. Plano recomendado de validação independente

Sem implementação nesta missão.

## Prioridade imediata

| Teste | Critério de aprovação |
|---|---|
| Falha em cada alocação do transporte | Nenhum descritor externo fechado |
| Armazenamento estático tipado | Comportamento consistente com otimizações |
| TCP sem `Tversion` | Liberação dentro do prazo definido |
| Sessão negociada ociosa | Permanece disponível conforme política |
| Quadro completado após expiração | Não despachado ao provedor |
| Timeout de envio efetivamente atingido | Liberação dos recursos |
| Escrita vazia em offset distante | Sem alteração indesejada |
| `OTRUNC` e `Twstat` | Resultado equivalente por classe de recurso |
| Erro na leitura de diretório | Cursor preservado conforme contrato |
| `INT_MIN` | Erro genérico sem comportamento indefinido |

## Antes da aprovação da bancada

1. Build ESP-IDF reproduzível.
2. Medição de memória interna disponível.
3. Medição da pilha durante carga.
4. Execução dos mesmos vetores binários do host.
5. Montagem Linux real pela rede.
6. Ensaios repetidos de conexão e desconexão.
7. Verificação de falha e retorno de Wi-Fi.
8. Perda silenciosa com dados pendentes.
9. Reinicialização do dispositivo durante operação.
10. Verificação de preservação dos interlocks e confirmação física.

A execução de tarefas envolvendo configuração persistente, privilégios ou bancada continua sujeita à autorização de 00i.

---

# 13. Encaminhamento à coordenação

## Proposta para Primo 001 — núcleo portátil

Resolver prioritariamente:

- B01 — armazenamento e tipo efetivo.
- C05 — cursor de diretório.
- C07 — contrato de truncamento.
- C08 — política de strings.
- C09 — extremos aritméticos.

Preservar a API síncrona enquanto o modelo de operações pendentes não estiver definido.

## Proposta para Primo 002 — transporte e validação

Resolver prioritariamente:

- B03 — prazo de negociação.
- C01 — destruição após inicialização parcial.
- C02 — aplicação dos prazos.
- C03 — orçamento de aceitação.
- C04 — resultados de opções TCP.
- C06 — escrita vazia do provedor sintético.
- C10 — critérios de recusa nos testes.
- M04 — rastreabilidade experimental.

## Decisões para 005

1. Aprovar a revisão da interface de armazenamento.
2. Definir os estados e temporizações iniciais do transporte.
3. Decidir o contrato comum de truncamento.
4. Estabelecer critérios mínimos de memória e recuperação para P2.
5. Manter `/events` e operações pendentes fora da primeira integração.

## Decisões para 00i

Autorizar posteriormente a validação física, com confirmação da placa, mapeamento dos GPIOs, configuração de memória e ambiente ESP-IDF.

Nenhuma intervenção de bancada é necessária para corrigir os defeitos de software identificados nesta auditoria.

---

# 14. Parecer final

**O embedded-9p está suficientemente maduro para iniciar uma integração experimental controlada com ESP-IDF.**

A arquitetura fundamental é sólida. Os ensaios realizados com o cliente Linux acrescentam evidência independente relevante, especialmente quanto a truncamento, comprimento dos recursos, consumo de FIDs e recuperação de falhas TCP.

As ressalvas mais importantes são:

1. A garantia de portabilidade do armazenamento estático precisa ser corrigida.
2. O orçamento de pilha deve considerar a tarefa completa.
3. Uma conexão sem negociação não deve ocupar indefinidamente a única sessão disponível.
4. Os caminhos de erro do transporte precisam receber o mesmo rigor aplicado ao codec.
5. Os testes negativos precisam demonstrar a causa correta das recusas.

Não recomendo uma reescrita do núcleo nem uma mudança ampla da arquitetura.

Recomendo uma rodada curta de correções dirigidas, seguida da integração P2 com medições independentes.

| Marco | Decisão recomendada |
|---|---|
| Continuidade do projeto | **Aprovada** |
| Início do desenvolvimento P2 | **Aprovado com condições** |
| Consolidação da interface pública | Aguardar B01 e C07 |
| Aprovação para operação contínua | Pendente |
| Aprovação para acionamento físico | Pendente de bancada |
| Exposição a redes não confiáveis | Não aprovada |

---

**Encerramento da missão**

- Referência auditada: `e2866fcbd0a876466fcd0915b383d467001b0ff8`.
- CI consultado: sucesso.
- Alterações no repositório: nenhuma.
- Commits produzidos: nenhum.
- Interfaces modificadas: nenhuma.
- Instalações ou operações privilegiadas: nenhuma.
- Bancada física: não acessada.
- Estado final da árvore: limpo.

**Auditoria encerrada. Aguardando deliberação de 005 e 00i.**

# INFRA-003 — Migração operacional

Codex • 00i e 005 • 2026-12-14T20:20:24+00:00

Base testada em main `896844678cc1b2b54641bec1baaae7f255c899cd`. O [CI 49374431619](https://github.com/maujabur/embedded-9p/actions/runs/49374431619) dessa base concluiu com sucesso. CI do novo commit documental pendente na publicação.

## Transferência e limites

Book4 limpo em `e62605902317b77b23d194eb967387f03cffa976`, um commit atrás na inspeção. A diferença era STATUS e o despacho M002-D-R. Nenhum arquivo local não rastreado ou ignorado relevante encontrado. Original preservado para recuperação e bancada auxiliar. Clone independente do GitHub em `~/dev/agentes/projetos/embedded-9p` na conta de desenvolvimento. Leitura HTTPS pública funcionou. GitHub CLI recebeu HTTP 401, portanto automações que exigem gh autenticado precisam de nova autorização. Git via SSH existente no servidor passou em leitura e push --dry-run para main. Origin do clone usa SSH. Nenhuma credencial transferida. O relatório é a única alteração versionada.

Sem instalação, alteração de serviço, teste privilegiado, USB ou firmware. A bancada Linux continua no book4, bloqueada. Nenhuma interface alterada.

## Evidência local no servidor

GNU Make 4.4.1, GCC 14.2.0, clang-19 19.1.7, arm-none-eabi-gcc 14.2.1. Uma execução por configuração, sequencial entre linhas, make -j4. Tempos de parede em segundos com relógio monotônico. RSS em KiB por wait4/ru_maxrss, máximo individual observado na árvore de processos, sem somar tarefas simultâneas. Compilação inclui link dos seis alvos e exclui execução. Diretórios independentes. Script matrix.py, resultados e logs privados em `~/dev/agentes/builds/infra003`.

| Configuração | Compilar s | RSS compilação | Testar s | RSS teste | Resultado |
|---|---:|---:|---:|---:|---|
| GCC | 1.034 | 63884 | 56.720 | 11920 | passou |
| Clang | 1.315 | 248124 | 56.792 | 73524 | passou |
| GCC SAN=1 | 3.033 | 135944 | 58.530 | 66956 | passou |
| Clang SAN=1 | 2.400 | 331520 | 58.614 | 73552 | passou |
| GCC -O2 -g -m32 | 1.138 | 71168 | 56.507 | 12944 | passou |

make test retornou zero nas cinco configurações. SAN=1 combina ASan e UBSan. Nenhum diagnóstico de AddressSanitizer ou runtime error encontrado. ELF i386 confirmado e executado. No GCC nativo foram 136685 verificações de codec, 1201619 de core, 599 TCP, 362 de falhas TCP, 76 do oráculo, 102 de guardas e 82 de simulação ponta a ponta, sem falhas. Mensagens de sinal nos testes de subprocessos correspondem a falhas simuladas.

Cortex-M freestanding com as opções da CI, objetos em série. Cada par abaixo segue a ordem codec/core.

| CPU | Compilar s | RSS KiB | text bytes | data/bss | Pilha estática e9p_session_handle |
|---|---|---|---|---|---|
| M0+ | 0.125 / 0.149 | 36432 / 40992 | 3173 / 3742 | zero | 920 bytes |
| M4 | 0.128 / 0.159 | 37172 / 40980 | 3217 / 3782 | zero | 920 bytes |

A estimativa de pilha vem de -fstack-usage. Pilha total, memória em execução no alvo e hardware permanecem sem validação.

## Operação pelo 00i

No book4, executar `ssh server-agents`. No servidor, executar `tmux attach -t embedded-9p`. Acesso direto em um comando com `ssh -t server-agents 'tmux attach -t embedded-9p'`.

Usar Ctrl+b, soltar e pressionar o número. 1 console, 2 codex, 3 primo-001, 4 primo-002, 5 primo-003 e 6 bancada. Ctrl+b w lista janelas. Ctrl+b d destaca a sessão. Depois usar exit no shell SSH externo. Repetir o acesso para retomar. As seis janelas foram verificadas com bash no clone. Nenhum agente foi iniciado. Após despacho, na janela 2 executar `codex-agente` ou na janela do Primo designado executar `kiro-agente`. A janela bancada não concede autorização física.

Somente um implementador por escopo. Para escritas simultâneas, aguardar coordenação de escopos distintos. Exemplo após autorização, substituindo N pelo identificador atribuído, no clone limpo e sincronizado:

```sh
git fetch origin
git worktree add -b trabalho-N ../embedded-9p-N origin/main
cd ../embedded-9p-N
git status -sb
```

Após reboot, reconectar por SSH, conferir `tmux ls` e executar:

```sh
cd ~/dev/agentes/projetos/embedded-9p
git status -sb
git worktree list
command -v codex-agente kiro-agente
bash ~/dev/agentes/builds/infra003/session.sh
tmux attach -t embedded-9p
```

O script preserva sessão existente e recria uma ausente com base de janelas 1. Se faltar o script, usar esta sequência apenas com sessão ausente no diretório acima:

```sh
tmux new-session -d -s embedded-9p -n console -c "$PWD"
for w in codex primo-001 primo-002 primo-003 bancada; do
  tmux new-window -d -t embedded-9p: -n "$w" -c "$PWD"
done
tmux attach -t embedded-9p
```

Reboot encerra processos. Reconferir worktrees, alterações locais e despachos antes de abrir os agentes manualmente. Em contingência, verificar o book4 com git status -sb, coordenar exclusividade e atualizar apenas por git pull --ff-only com árvore limpa.

## Continuidade

Perfil remoto Codex autenticado. O sandbox somente leitura conseguiu ler STATUS, decisões, missões, relatórios e auditorias. [M002-D-R](../missions/20261214_M002D-review.md) preparada e ainda sem execução. Aguardar 005. Na retomada conferir AGENTS.md, D005, missão M002-D, auditoria M002-C-R, implementação `0898b961563e93962c4655b85c6d1633a0382129` e relatório `e62605902317b77b23d194eb967387f03cffa976`. Entre implementação e base testada só mudaram registros de coordenação. A matriz de infraestrutura não decide a aceitação.

Sugestões para linux-toolbox incluem validar Git SSH e API separadamente, detectar clang versionado e oferecer criação idempotente de sessões. Para Operation Manager, registrar por janela missão, SHA, branch, worktree e responsável, impedir escritores concorrentes no mesmo escopo e distinguir recuperação de sessão de autorização para retomar trabalho. Ambos os projetos permaneceram intactos.

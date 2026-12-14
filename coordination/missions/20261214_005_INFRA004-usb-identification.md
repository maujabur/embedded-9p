# INFRA-004A — Inventário USB não disruptivo da bancada remota

Coordenação: 005. Executor: Codex remoto, janela bancada, server. Estado: autorizado para observação sem abertura da interface.

Contexto: INFRA-003 concluída em 231d6046d14315640a57cc54e5249ab959231ed6; ESP32 físico será conectado pelo 00i. O Exhibit permanece desabilitado. O inventário anterior de /dev/ttyACM0 pertencia ao Exhibit e não deve ser reutilizado sem identificação.

Objetivos:
- Observar dmesg/journal de conexão, lsusb, sysfs, udevadm info, /dev/serial/by-id e by-path, VID/PID, número de série quando disponível, interface, nó, driver, topologia e permissões/grupos.
- Verificar leitores ou serviços que ocupam a interface por /proc e ferramentas read-only (sem abrir a porta).
- Registrar identidade persistente, ausência de ambiguidade e possíveis mudanças de enumeração após reset, somente como hipótese antes de teste autorizado.
- Conferir versão do ESP-IDF 6.0.2 e SDKs necessários; comparar com versão conservadora de referência 5.5.6 sem instalar/trocar ainda. Registrar comandos propostos de build/flash/monitor sem executá-los.
- Informar o 005 e 00i o nó encontrado e qual placa física corresponde ao cadastro.
- Registrar resultados em coordination/reports e publicar relatório scoped via Git, sem alterar código nem STATUS/DECISIONS.

Não usar sudo, esptool, idf.py flash/monitor, picocom, reset, DTR/RTS, BOOT, GPIO, alimentação controlada, abertura serial ou instalação; não interromper serviços. Não executar M002-D-R nesta missão. A simples conexão física é feita pelo 00i. A autorização desta missão não abrange gravação ou operações elétricas. Parar se houver identificação ambígua, ocupação alheia ou comportamento inesperado.

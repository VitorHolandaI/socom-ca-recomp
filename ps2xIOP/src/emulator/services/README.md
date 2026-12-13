# ps2xIOP/src/emulator/services

Os serviços que o emulador do IOP oferece em volta da CPU: carregar um IRX e
atender RPC vindo do EE. Quem usa é `../iop_emulator.cpp`, que é dono de um
`IopRpcBridge` e chama o `IopModuleLoader` em `loadImage`. Nada aqui fala com
o host direto: tudo passa pela interface `IopHost`
(`../../../include/ps2x/iop/iop_host.h`).

## Arquivos

- `iop_module_loader.{h,cpp}`: lê um IRX (do disco via `IopHost` ou da RAM do
  EE), aplica as relocações e copia a imagem para a `IopMemory`
  (`../core/iop_memory.h`), abaixo de `HeapBase`. Devolve entry, gp e o
  próximo endereço livre para o módulo seguinte. Chamado só por
  `../iop_emulator.cpp`.
- `iop_module_argv.h`: monta o `argc`/`argv` que o `_start` de um módulo
  recebe. `moduleStartStrings` põe o caminho em `argv[0]` e separa o bloco
  de argumentos do `MOD_LOAD` nos `\0`; `packModuleArgv` gera a tabela de
  ponteiros seguida das strings. Usado por `loadImage` em
  `../iop_emulator.cpp`. Sem isso o 989snd lia `stream_priority=18` como
  ponteiros e ficava com as prioridades padrão.
- `iop_rpc.{h,cpp}`: `IopRpcBridge`, os imports `sifman`/`sifcmd` e o
  despacho de RPC. Guarda os servidores que os módulos registram
  (`sceSifRegisterRpc`) e, em `handleRpc`, copia os dados do EE para o
  buffer do servidor e roda o handler do módulo pelo `IopGuestExecutor`
  (implementado em `../iop_emulator.cpp`). Também atende
  `sceSifGetOtherData` (sifcmd 23): copia da RAM do EE (`IopHost::readGuest`)
  para a do IOP. O 989snd usa isso para ler o descritor e os dados dos
  streams VAG (música, vozes) que o jogo deixa na RAM do EE.
- `iop_snd_rpc_trace.{h,cpp}`: `traceSoundRpc`, o diagnóstico
  `PS2X_TRACE_SND_RPC` das chamadas ao 989snd (SID `0x123456`). Chamado por
  `iop_rpc.cpp` antes de despachar. Usa `iop_snd_batch.h` para abrir o fn 77.
- `iop_snd_batch.h`: o formato do lote de comandos do 989snd (fn 77):
  `int32 n` e, por comando, `int16 id`, `int16 bytes`, argumentos alinhados
  em 4. `parseSoundBatch` lança `runtime_error` em lote cortado;
  `SoundBatchNovelty` decide quais lotes viram linha de log (as 8 primeiras
  vezes de cada comando), para o polling por quadro não inundar o log.

## Fluxo

`MOD_LOAD` (em `../../modules/loadfile.cpp`) -> `IopEmulator::loadImage` ->
`IopModuleLoader::load` -> `packModuleArgv` -> `_start(argc, argv)` do módulo
-> o módulo registra seus servidores no `IopRpcBridge`. Depois, cada RPC do
EE entra por `IopRpcBridge::handleRpc`.

## Como usar

- Ver o que o jogo pede ao driver de som:
  `PS2X_TRACE_SND_RPC=1` (linhas `[sndrpc] #n fn=..` e
  `[sndrpc:lote] <id>(<palavras em hex>)`).
- Testes: `../../../tests/iop_module_args_tests.cpp` e
  `../../../tests/iop_snd_batch_tests.cpp` e
  `../../../tests/iop_sif_other_data_tests.cpp` (como rodar em
  `../../../tests/README.md`).

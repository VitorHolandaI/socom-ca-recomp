# ps2xIOP/src/emulator/core

O hardware do IOP que o emulador simula: CPU, memória, kernel de threads e o
chip de som. Tudo aqui é independente do host (sem Raylib, sem SO); quem liga
ao resto é `../iop_emulator.cpp`, que é dono de um `IopMemory`, um `IopKernel`
e um `IopSpu2Clock`, e fala com o runtime só pela interface `IopHost`
(`../../../include/ps2x/iop/iop_host.h`).

## Arquivos

- `iop_cpu.{h,cpp}`: interpretador do R3000A (`IopCpuCore`, `IopCpuState`).
  Lê e grava pela `IopMemory`. Chamado por `../iop_emulator.cpp` (`runCpu`).
  Simula o atraso de carga do R3000: o valor de um `lw` só chega ao
  registrador depois da instrução seguinte. `lwl`/`lwr` são a exceção e
  enxergam a carga pendente no mesmo registrador, senão o par usado para
  ler palavra desalinhada devolvia metade lixo (teste em
  `../../../tests/iop_unaligned_load_tests.cpp`).
- `iop_pc_probe.h`: `IopPcProbe`, a sonda de `PS2X_IOP_PROBE_PC`. Guarda a
  lista de endereços e quantas vezes cada um ainda pode ser registrado; o
  `step` de `../iop_emulator.cpp` consulta `hit(pc)` antes de executar a
  instrução e imprime `IopPcProbe::line` (registradores e thread atual).
- `iop_kernel.{h,cpp}`: threads do IOP (`IopThread`, `IopKernel`): fila de
  prontos, espera e despertar por ciclo. O laço `runCycles` do emulador
  pergunta a ele qual thread roda e quando é o próximo despertar.
  `describeThreads()` devolve a tabela de threads (estado, prioridade, pc,
  fatias de tempo) que o emulador imprime com `PS2X_IOP_TRACE_THREADS`.
- `iop_memory.{h,cpp}`: os 2 MB de RAM do IOP, o scratchpad, o heap dos
  módulos e os registradores de hardware. O heap (`HeapBase` a `HeapLimit`)
  é first-fit a partir de baixo e reaproveita bloco liberado: o 989snd
  troca de banco de som a cada missão e, sem isso, os bancos seguintes não
  cabiam (`AllocSysMemory` devolvia 0). `maxFreeMemory()` é o maior buraco,
  `totalFreeMemory()` a soma; quem pergunta é `../imports/iop_sysmem.cpp`
  e `../imports/iop_heaplib.cpp`. Os registradores comuns ficam num
  mapa; os do SPU2 (`0x1F900000` a `0x1F9007FF`) vão direto para o `IopSpu2`
  que ele guarda (`spu2()`). Também é ele que inicia o DMA do som: escrever
  `CHCR` com o bit 24 nos canais 4 (`0x1F8010C8`) e 7 (`0x1F801508`) chama
  `IopSpu2::startDma` com a RAM do IOP. Transferência manual: copia na hora,
  avança `MADR` e agenda a IRQ (`takeDmaStart`, lido pelo emulador). AutoDMA:
  não agenda nada, a IRQ vem do chip, e a leitura de `MADR` devolve o cursor
  do stream (o libsd lê isso em `sceSdBlockTransStatus`).
- `iop_spu2.h`: a classe `IopSpu2` e o mapa de registradores (`spu2reg`).
  Dois núcleos de 24 vozes ADPCM, 2 MB de RAM de som, DMA e AutoDMA.
  A implementação está dividida em três arquivos:
  - `iop_spu2.cpp`: DMA manual, AutoDMA em blocos de 1024 bytes (512 L +
    512 R, 256 frames), mixagem dos dois núcleos e `advance()`.
  - `iop_spu2_registers.cpp`: `read16`/`write16`: KON/KOFF, TSA e porta de
    dados, ENDX, NAX, ENVX, endereços de 20 bits.
  - `iop_spu2_voices.cpp`: key on/off, caminhada pelos blocos ADPCM com as
    flags de loop, `PITCH` com interpolação linear.
- `iop_spu2_adpcm.{h,cpp}`: decodifica um bloco PS-ADPCM (16 bytes viram 28
  amostras, 5 filtros). Usado por `iop_spu2_voices.cpp`.
- `iop_spu2_envelope.{h,cpp}`: `Spu2Envelope`, o ADSR de uma voz (fórmula do
  psx-spx). Usado por `iop_spu2_voices.cpp`; `ENVX` lê o nível dele.
- `iop_spu2_clock.{h,cpp}`: `IopSpu2Clock` roda o chip no relógio do IOP, um
  frame de 48 kHz a cada 768 ciclos, em passos de até 64 frames. Entrega os
  frames ao `AudioFrameSink` do host e devolve as interrupções que subiram.
  Chamado por `serviceSpu2()` em `../iop_emulator.cpp`.

## Fluxo do som

1. O 989snd (IRX original, interpretado) escreve registradores e inicia DMA.
   `IopMemory` repassa ao `IopSpu2`.
2. A cada volta de `runCycles`, `serviceSpu2()` chama `IopSpu2Clock::runTo`
   com o ciclo atual. Ele chama `IopSpu2::advance(frames, buffer)`.
3. Se o host devolve um `AudioFrameSink` (`IopHost::audioFrameSink()`), os
   frames estéreo de 16 bits vão para ele. Se devolve `nullptr`, `advance`
   recebe `nullptr`: ENDX, NAX, envelopes, consumo do AutoDMA e interrupções
   continuam iguais, mas nada é decodificado nem mixado. É o caso de
   `PS2X_HEADLESS=1` e de `PS2X_AUDIO=0`.
4. Interrupções: DMA do núcleo 0 é a IRQ `0x24`, do núcleo 1 a `0x28`, e o
   `IRQA` do chip é a IRQ 9. `runTo` para no primeiro passo que levanta uma,
   para o handler do libsd rodar antes de o chip consumir mais dado.

## O que a v1 não faz

Reverb (o jogo deixa `EVOL` em zero no boot, então não faz falta ali), ruído,
modulação de pitch (`PMON`), varredura de volume (vai direto ao valor final) e
voz desligada não lê RAM (no hardware ela segue andando e pode disparar IRQA).
O estado do chip não entra no savestate, nem o resto do IOP: depois de
`PS2X_LOAD_STATE` o 989snd não tem os bancos da missão e o jogo fica mudo.
Som só em sessão que começou do boot.

## Diagnóstico e teste

- `PS2X_SPU2_TRACE=1`: uma linha por segundo emulado em que algo mudou
  (`[spu2] kon=... dma_in=... dma_n=<n>@<endereço> chunks=... voices=a+b`).
- `PS2X_IOP_TRACE_THREADS=<s>`: a cada `<s>` segundos emulados, uma linha
  `[iop-thread] id=.. <estado> prio=.. pc=.. ra=.. entry=.. wait=.. slices=..`
  por thread. Serve para ver qual thread gira e qual nunca roda.
- `PS2X_IOP_PROBE_PC=46e7c,47364`: cada vez que o IOP chega num desses
  endereços (hex, da imagem carregada) sai uma linha
  `[iop-probe] pc=.. th=.. v0=.. a0=.. a1=.. a2=.. a3=.. ra=..`, até 200
  por endereço. Pôr a sonda logo depois de um `jal` mostra o retorno dele.
- Testes do IOP em `../../../tests` (heap, tabela de threads, `lwl`/`lwr`,
  sonda de PC).
- Testes: suíte `ps2_spu2` em `ps2xTest/src/ps2_spu2_*_tests.cpp` (ADPCM,
  envelope, registradores, vozes e loop, IRQA, DMA manual, AutoDMA, memória,
  relógio). Rodar: `tools/medicao/suites.sh ps2_spu2`.

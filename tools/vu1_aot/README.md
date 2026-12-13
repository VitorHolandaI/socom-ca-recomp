# vu1_aot

Emissor C++ direto por bloco básico para o microcódigo do VU1 a partir de um blob e do `inventory.json` gerados por `PS2X_VU1_DUMP_PROGS=1`.

- `generate.py`: descobre pares alcançáveis (incluindo tabelas de salto `B` após `JR`) e gera `runCompiledPair` + `compiledCodeHash`.
- `emit_cpp.py`: traduz instruções Upper (FMAC/ITOF/FTOI) e Lower (LQ/SQ/LQI/SQI/IALU/Branch/XTOP) para C++ direto, delegando instruções raras ou de sincronia (`XGKICK`, `DIV`, `ESUM`, `MFP`, `FMAND`/`FMEQ`, `E-bit`) para o interpretador exato (`stepPair`).
- `emit_fmac_lanes.py`: emissor alternativo dos FMAC `ADD`/`SUB`/`MUL`/`MADD`/
  `MSUB` em quatro lanes SSE. Só `generate.py` importa (`_emit_upper`), e só
  com `--fmac-lanes`; o código emitido chama as funções `vu1lanes::` de
  `ps2xRuntime/include/runtime/ps2_vu1_fmac_lanes.h`. O que ele não cobre
  (`OPMULA`, `OPMSUB`, destino vazio, `MAX`, `ITOF`...) segue por `emit_cpp.py`.
- `test_emit_fmac_lanes.py`: testes desse emissor e da opção em `generate.py`.
  O gancho `--clip-pass-hook` é testado em `test_generate.py`.
- `disasm.py`: desmonta o blob, por comando do SOCOM CA (`--command 10`) ou por
  faixa (`--range 0970 0A90`). Lê com `program_flow.py`. Testes em `test_disasm.py`.
- `program_flow.py`: fluxo de controle do blob (desvios, JR, alcance), usado por
  `generate.py` e `flag_liveness.py`.
- `flag_liveness.py`: acha os FMAC cujo MAC nenhum `FMAND`/`FMEQ`/`FMOR` nem o
  fim do programa pode ver. `generate.py` envolve esses pares em
  `m_flagsUnread`; com `PS2X_VU1_LAZY_FLAGS` eles só somam os bits sticky. Se o
  programa tiver `FSAND`/`FSEQ`/`FSOR`/`FSSET`, nenhum par é marcado.
- `test_flag_liveness.py`: testes da análise. Rode os dois arquivos com
  `python3 -m unittest discover -s tools/vu1_aot -p 'test_*.py'`.
- `test_generate.py`: testes unitários da descoberta e determinismo do gerador.

`generate.py` e `generate_vu0.py` gravam a saída com `write_if_changed`: se o
texto gerado é igual ao que está no disco o arquivo não é tocado, e o build não
recompila a unity do AOT à toa.

## VU0

- `generate_vu0.py <captura> <saida.inc>`: lê todos os `<hash>.bin` de uma
  captura de `PS2X_VU0_DUMP_PROGS` (blocos de 4 KB) e emite um runner por
  bloco, reaproveitando os blocos básicos de `generate.py`. O runtime escolhe
  pelo hash do código que está na memória do VU0.
- `test_generate_vu0.py`: testes dessa parte.
- `--fmac-lanes`: ADD/SUB/MUL/MADD/MSUB em quatro lanes SSE, como no VU1.
- Valide com `PS2X_VU0_AOT=1 PS2X_VU0_AOT_CHECK=1`.
- `--exact-entry <hash>:<pc>`: entrada que fica no interpretador exato. O
  tempo simplificado não faz as paradas de dependência, e um `FMAND` pode ler
  as flags de outra instrução. No SOCOM, a entrada `647f2224c859b92a:0x0` precisa disso.

## `--interpret-unliftable`

Padrão desligado. Em vez de encerrar o bloco num par que o gerador não traduz,
chama `stepPair` e segue só se `compiledStateReady()`. Sem a opção, a saída é a
de referência. Valide com `PS2X_VU1_AOT_CHECK=1`.

## `--fmac-lanes`

Padrão desligado; sem a opção a saída é a de referência, byte a byte. Com ela,
cada FMAC coberto vira:

1. Operandos em `__m128` (`loadNormalized`/`splatNormalized`) e uma operação
   SSE por instrução. `MADD`/`MSUB` continuam como produto e soma separados
   (dois arredondamentos, igual ao PS2).
2. Par sem leitor de flags (`flag_liveness.py`) e `PS2X_VU1_SKIP_UNREAD_FLAGS`
   ligado: as saídas rápidas de `resolveFmacFlags` ficam inline
   (`singleOpLimitLanes` ou `sumKeepsRangeLanes`) e o resultado é gravado com
   `storeLanes`, sem chamada.
3. Par com leitor de flags, `ADD`/`SUB`/`MUL` e `PS2X_VU1_SIMD_FLAGS` ligado:
   resultado todo normal enfileira só o sinal (`queueFmacFlags`), igual à
   primeira saída de `classifyFmacSimd`.
4. Qualquer outro caso chama `applyFmacDest`/`applyFmacDestAcc` com os mesmos
   quatro floats que o emissor escalar calcularia. Esse é o caminho de
   referência.

Como ligar no build PGO: `VU1_GENERATE_FLAGS=--fmac-lanes
tools/pgo/build_pgo_runner.sh`. O build precisa de SSE2 (o runner já usa
`-msse4.1`) e não pode ter FMA ligado (`-mfma`, `-march=native`): produto e
soma fundidos mudam o arredondamento de `MADD`/`MSUB`, no emissor escalar
também.

Valide com `PS2X_VU1_AOT_CHECK=1` (esperado 0 divergências) e a suíte
`tools/medicao/suites.sh vu1_fmac_lanes ps2_vu1`.

Medido em 2026-12-06 (savestate `slot1`, headless, `taskset -c 0-3`, os dois
lados com PGO treinado do zero pelo mesmo script):

- Suítes: `vu1_fmac_lanes` 6/6, `ps2_vu1` 50/50.
- Oráculo: 0 divergências em 517.000 execuções (`slot1`) e 678.000
  (`mission_start`).
- FPS reais, 12 pares alternados (6 com a referência primeiro, 6 com a ordem
  invertida): mediana 25,46 sem a opção e 28,36 com ela, +2,89 (+11,3%),
  ganho em 10 de 12 pares. Nos dois pares perdidos o lado novo caiu para 20 e
  23 FPS; um deles ficou travado em 40 FINISH/s com o dobro de linhas
  `[dispatch]` no log (hoje só com `PS2X_DISPATCH_STATS`), sinal de outro estado
  do jogo depois do savestate.
- `perf` (fatia das amostras do processo): `resolveFmacFlags` 3,13% para
  1,01%, `classifyFmacSimd` 5,15% para 3,63%, thread da VU1 46,7% para 44,1%.
- `assists.fp`: 254 em 5 s com a opção, 460 sem. As lanes fora do destino não
  geram denormais que pesem.

`PGO_BUILD` e `AOT_INC` em `tools/pgo/build_pgo_runner.sh` deixam montar os
dois runners lado a lado sem apagar `build/pgo_best`.

## `--pending-p-blocks`

Deixa os blocos compilados rodarem com um resultado da EFU (o `P` de `ESUM`,
`ERLENG` etc.) ainda em voo. Sem a opção, `runCompiledPair` e a saída de cada
par interpretado recusam o estado enquanto `m_efu` tem entrada válida, e como
só o início de bloco tem entrada na tabela, o resto do bloco vai par a par
pelo interpretador. No blob `0c72f450579ee02c` do SOCOM CA isso pegava o laço
de vértices `0x2BD8`..`0x2CD0`: o `ESUM` em `0x2C00` (12 ciclos) mandava os 25
pares seguintes para o `stepPair`, uma vez por vértice.

Por que é exato: nenhum par levantado lê nem escreve `P`. `ESUM`, `MFP` e
`WAITP` seguem pelo `stepPair` dentro do bloco, e o par interpretado chama
`commitReadyPipelines` antes se houver `P` pendente. Com dois resultados em
voo ao mesmo tempo o estado continua recusado (`compiledStateReadyBesidesP`
em `ps2_vu1.h`): uma entrega atrasada das duas poderia sair fora de ordem.

Medido em 2026-12-06 (`PS2X_VU1_GPU_CLIP=1`, limite de 30):

- Oráculo `PS2X_VU1_AOT_CHECK` sem o recorte na GPU: 0 divergências em
  tiroteio, slot1 e início de missão (437 a 584 mil execuções cada).
- Fotos sem janela, antes contra depois: 0 pixels diferentes nas três cenas.
- Pares interpretados no tiroteio: de 1 em cada 7,8 para 1 em cada 55
  (`PS2X_VU1_TRACE_INTERPRETED`).
- FPS no tiroteio, seis pares alternados: mediana 26,89 sem a opção (26,01 a
  32,95; a rodada de 32,95 trocou de cena no meio) e 30,00 com ela (29,83 a
  30,00). `VU1+GS` cai de 80 a 89% para 67 a 73% (uma rodada de cada lado).

O que sobra interpretado nesse laço: o desvio `0x2CC0` com `FMAND` no delay
slot (dois pares por vértice, 62% do que ainda cai no interpretador) e, dentro
do bloco, `ESUM`, `MFP` e três `FMEQ`. Teste em `test_generate.py`
(`test_a_pending_p_keeps_the_block_only_when_asked`).

## `--direct` (`generate_vu0.py`)

`direct_vu0.py` converte em C++ puro as rotinas do VU0 e gera `vu0RunDirect()`.
As que são só conta de vetor saem dele; as com flags, inteiros, `Q` ou desvio
para frente vêm de `direct_path.py` (percorre cada caminho com a regra de espera
do interpretador), que usa `path_ops.py` para decodificar o par. Quem usa:
`generate_vu0.py` anexa a saída ao include do VU0, e
`ps2xRuntime/src/lib/vu/ps2_vu0_direct.cpp` chama. Liga com `PS2X_VU0_DIRECT=1`;
`PS2X_VU0_DIRECT_CHECK=1` compara com o interpretador.

## `--lift-program-end` (`generate_vu0.py`)

`program_end.py` compila o par com bit E e o delay slot, que antes caíam
sempre no `stepPair` (~45% dos pares interpretados do VU0 no tiroteio). Quem
usa: `generate.py` (`block_functions(lift_end=True)`) pede o par ao
`program_end.py` quando o bloco chega nele; o laço de despacho devolve `Ended`.
Desligado por padrão; valide com `PS2X_VU0_AOT_CHECK=1`.

## `--lift-mac-reads`

Traduz `FMEQ`, `FMAND` e `FMOR` (leem o MAC já entregue e um VI) em vez de
mandá-los ao `stepPair`. Libera também o desvio que tem um deles no delay slot,
como `0x2CC0` do SOCOM CA, que no confronto era cerca de dois terços dos pares
ainda interpretados. Nenhum dos três atrasa a leitura do desvio seguinte
(`delaysNextBranchRead` falso). Fica desligado no `generate_vu0.py`, cujo tempo
simplificado pode ler flags de outra instrução. Testes em `test_generate.py`
(`MacFlagReadTest`). Valide com `PS2X_VU1_AOT_CHECK=1` sem o recorte na GPU.

Medido em 2026-12-08 num save de confronto, sem janela, nos 30 s iniciais:
oráculo com 0 divergências no confronto, tiroteio e `slot1` (672 a 755 mil
execuções cada); FPS em 9 pares alternados, mediana 24,6 sem a opção e 27,0
com ela, ganho em 8. As rodadas variam de 17 a 29: o jogo espera o vblank, e
quadro que passa de 33 ms cai para 20 FPS.

## `--native-vertex-hook`

Só para o blob `0c72f450579ee02c`: antes do bloco em `0x0970` chama
`runNativeTransform` quando `PS2X_VU1_NATIVE=1`. Teste em `test_generate.py`
(`NativeVertexHookTest`).

## `--command-trace-hook`

Só para medir: põe no laço de despacho a chamada de `PS2X_VU1_TRACE_COMMANDS`
(`ps2xRuntime/src/lib/vu/ps2_vu1_command_trace.cpp`). O binário do jogo não
usa.

## `--clip-pass-hook`

Só para o blob `0c72f450579ee02c` do SOCOM CA (o gerador recusa outro hash).
Põe no laço de despacho uma checagem antes da busca do bloco: com
`PS2X_VU1_GPU_CLIP` ligado e o PC em `0x3770`, chama
`VU1Interpreter::passClipperThrough` e o clipper não roda. Em `0x35F8` (o
clipper de dois vértices, que continua exato) desliga a nota do triângulo
anterior. Sem a chave de ambiente o custo são duas comparações por bloco. O que acontece depois está em
`ps2xRuntime/src/lib/vu/README.md` e `ps2xRuntime/src/lib/gs/README.md`.

## Estado que os blocos compilados suportam

- `DIV`: o `Q` é entregue por `commitReadyPipelines`, que também grava as flags
  D/I no status.
- Escrita de VI seguida de um desvio que lê o mesmo registrador: o bloco guarda
  o valor antigo em `viBackup`. Se o bloco sair entre os dois, o valor vai para
  `recordViWriteForBranch` e o interpretador executa o desvio.
- Cadeia de escritas seguidas no mesmo VI: o `viBackup` é salvo antes da
  primeira, igual ao interpretador (ver `ps2xRuntime/src/lib/vu/README.md`).
  Um `.inc` gerado antes desta regra precisa ser regerado.
- `P` em voo: só com `--pending-p-blocks` (seção acima); sem a opção o estado
  é recusado e o interpretador assume até a entrega.
- XGKICK em andamento: cada par avança por `advanceOneCycle`, para o envio ler a
  memória depois das escritas daquele ciclo.
- Ainda no interpretador: desvio pendente, EFU em andamento, E-bit e as
  instruções que o gerador não traduz.

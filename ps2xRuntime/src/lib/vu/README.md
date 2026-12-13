# `src/lib/vu`: interpretador do VU1

O jogo manda microprogramas de geometria (transformação, clipping, skinning)
para o VU1. Esta pasta os executa instrução a instrução e entrega os pacotes
GIF resultantes ao GS. É o maior consumidor de CPU da `GameThread` hoje (perfil
de dez/2026: ~40% das amostras), então o custo por instrução importa.

## Arquivos

- `ps2_vu1_core.cpp`: ciclo de vida da execução. `execute`/`resume`/`run`
  decodificam o par superior+inferior, modelam o pipeline (FMAC, FDIV, EFU,
  stores, flags) e controlam o XGKICK. Quem chama: os callbacks MSCAL/MSCNT em
  `../ps2_runtime.cpp` (`syncCoreSubsystems`). Fala com `ps2_vu1_upper.cpp` e
  `ps2_vu1_lower.cpp` (execução das instruções) e com `PS2Memory` só para
  enviar o pacote do XGKICK (`submitGifPacket`).
- `ps2_vu1_upper.cpp`: instruções FMAC (ADD, MUL, MADD, OPMULA...). Chamado por
  `run` via `execUpper`.
- `ps2_vu1_lower.cpp`: instruções inteiras, load/store, branch, EFU, DIV/SQRT.
  Chamado por `run` via `execLower`.
- `ps2_vu1_detail.h`: declarações internas compartilhadas pelos três `.cpp`.
- `ps2_vu1_fast_check.cpp`: oráculo diferencial do modo rápido. Roda cada
  programa no modo exato (efeitos reais) e numa cópia no modo rápido, e compara
  estado, memória de dados do VU1 e pacotes GIF. Header em
  `../../../include/runtime/ps2_vu1_fast_check.h`.

- `ps2_vu1_inventory.{h,cpp}`: inventário dos microprogramas. `ps2_vu1_core.cpp`
  chama os ganchos em `execute`, `resume` e `run`; ninguém mais depende dele.
  Grava um blob por hash do `vuCode` e um `inventory.json` com chamadas,
  retomadas, ciclos e opcodes por `(hash, pc de entrada)`.

- `../../../include/runtime/ps2_vu1_flag_shortcut.h`: diz quando as flags de
  `ADD`/`SUB`/`MUL` saem do próprio float, sem a conta em `long double`. Usado
  por `normalizeFmacResult` em `ps2_vu1_core.cpp`; o teste A/B está em
  `ps2xTest/src/ps2_vu1_tests.cpp`.

- `../../../include/runtime/ps2_vu1_fmac_lanes.h`: pedaços do caminho FMAC em
  quatro lanes SSE (`normalizeOperands`, as saídas rápidas de
  `resolveFmacFlags`, `storeLanes`). Usado por `ps2_vu1_simd_flags.cpp` e pelo
  código que `tools/vu1_aot/generate.py --fmac-lanes` emite, incluído em
  `ps2_vu1_aot_unity.cpp`. Testes em `ps2xTest/src/ps2_vu1_fmac_lanes_tests.cpp`,
  que comparam cada função com a regra escalar de `ps2_vu1_core.cpp`.
- `ps2_vu1_clip_pass.cpp` (header em `include/runtime/ps2_vu1_clip_pass.h`):
  `PS2X_VU1_GPU_CLIP`, só para o microprograma `0c72f450579ee02c` do SOCOM CA.
  O laço dos blocos compilados (gerado com `--clip-pass-hook`) chama
  `passClipperThrough` quando o PC chega no clipper de triângulos (`0x3770`):
  `planeDistances` calcula o que o clipper calcularia (distância de cada
  vértice aos cinco planos). Se os três vértices estão fora de um mesmo plano,
  `dropTriangle` devolve `vi10 = 0`, como o clipper do jogo quando o polígono
  esvazia, e os três chamadores pulam o kick; no `slot1` isso é cerca de 90%
  do que chega ao clipper. Senão `passTriangleThrough` deixa o triângulo sair
  inteiro, como se nenhum plano estivesse ligado. Os 64 ciclos da rotina são
  avançados por `advanceQuietTo`, que só anda ciclo a ciclo enquanto algum
  pipeline ou XGKICK tem o que entregar (sem teste unitário: precisa do laço
  gerado; a paridade de imagem é o que cobre). A cada `XGKICK` do pacote em
  112, `startXgkick` chama `noteUnclippedKick`, que lê as posições float do
  buffer 150, e `finishXgkick` manda o pacote com a nota de
  `runtime/gs/gs_unclipped_note.h` na frente (`submitUnclippedKick`). O
  triângulo continua valendo depois do primeiro kick (`m_clipPassLive`) porque
  os comandos de multitextura chutam o mesmo buffer de novo, uma vez por passe,
  só trocando ST; sem a nota nesses passes eles saem com ponto fixo estourado.
  O clipper de dois vértices (`0x35F8`) continua exato e desliga a nota. Quem
  recorta passa a ser o backend GL (`../gs/README.md`). Não é bit exato, então
  o oráculo `PS2X_VU1_AOT_CHECK` acusa diferença com a chave ligada. Testes em
  `ps2xTest/src/ps2_vu1_clip_pass_tests.cpp`.
- `ps2_vu1_interpreted_trace.cpp` (header em
  `include/runtime/ps2_vu1_interpreted_trace.h`): `PS2X_VU1_TRACE_INTERPRETED`.
  O laço de `run` em `ps2_vu1_core.cpp` chama `traceInterpretedPair` quando os
  blocos compilados estão ligados e mesmo assim um par vai para o `stepPair`;
  a cada milhão sai uma linha `[vu1-interp]` com os PCs mais interpretados.
  Foi assim que apareceu o laço `0x2BD8` (ver `--pending-p-blocks` em
  `tools/vu1_aot/README.md`). Testes em
  `ps2xTest/src/ps2_vu1_interpreted_trace_tests.cpp`.
- `ps2_vu0_caller_trace.cpp` (header em
  `include/runtime/ps2_vu0_caller_trace.h`): `PS2X_VU0_TRACE_CALLERS`.
  `PS2Runtime::executeVU0Microprogram` (`../ps2_runtime.cpp`) chama
  `traceMicroprogramCall` com a entrada do microprograma e o `ra` do EE; a
  cada 200 mil chamadas sai uma linha `[vu0-callers]`. Testes em
  `ps2xTest/src/ps2_vu0_caller_trace_tests.cpp`.
- `ps2_vu_rounding.cpp` (`../../../include/runtime/ps2_vu_rounding.h`,
  `VuRoundTowardZero`): arredonda para zero (SSE e x87) enquanto o objeto
  vive. Usado por `VU1Interpreter::run` (`ps2_vu1_core.cpp`). O x87 conta
  porque o cálculo exato de flags usa `long double`.
- `ps2_vu1_code_hash.h`: FNV-1a da memória de microcódigo, usado pelo inventário
  e para conferir se o código gerado é do blob carregado.
- `ps2_vu1_aot_stub.cpp`: usado quando o build não tem código gerado.
- `ps2_vu1_aot_unity.cpp`: no build AOT substitui os três `.cpp` do
  interpretador e o stub, para o compilador expandir tudo em cada par gerado
  por `tools/vu1_aot/generate.py`.

## Fluxo

`MSCAL`/`MSCNT` (VIF1) -> callback em `ps2_runtime.cpp` -> `VU1Interpreter::
execute|resume` -> `run` (laço por par de instruções) -> `XGKICK` ->
`finishXgkick` -> `PS2Memory::submitGifPacket` -> GS.

## Como usar

- Padrão: modo exato, sem nenhuma variável.
- `PS2X_VU1_FAST=1`: não rastreia latência de VF/VI/ACC (valem no issue).
  Mantém stalls de Q/P/FDIV/XGKICK e o pipeline de flags. Experimental.
- `PS2X_VU1_FAST_CHECK=1`: ativa o oráculo. Imprime `[vu1-check]` com as
  divergências (até 10 detalhadas) e um resumo a cada 500 execuções. Custa uma
  cópia do interpretador por execução: use só para validar.
- `PS2X_VU1_FLAG_SHORTCUT=1`: liga o atalho de flags. Bit a bit igual ao caminho
  exato; com `FAST_CHECK`, o oráculo valida os dois juntos.
- `PS2X_VU1_DOUBLE_FLAGS=1`: classifica o resultado FMAC em `double` e só cai
  para `long double` quando cai exatamente em `FLT_MIN`/`FLT_MAX`. Bit a bit
  igual; o oráculo valida e o teste A/B está em `ps2_vu1_tests.cpp`.
- `PS2X_VU1_LEAN_RESET=1`: não zera o buffer de 64 KB do `XGKICK` (VU0 e VU1);
  os bytes são sempre escritos antes de lidos. Teste A/B em `ps2_vu1_tests.cpp`.
- `PS2X_VU1_AOT=1`: usa os pares compilados (build com `PS2X_VU1_AOT_INC`).
- `PS2X_VU1_AOT_CHECK=1`: oráculo com a cópia usando os pares compilados.
  Confira `compiled_pairs` no resumo: zero significa que nada foi validado.
- `PS2X_VU1_TRACE_INTERPRETED=1`: lista os PCs do VU1 que ainda rodam no
  interpretador com os blocos compilados ligados (linhas `[vu1-interp]`).
- `PS2X_VU0_TRACE_CALLERS=1`: lista quem chama os microprogramas do VU0
  (linhas `[vu0-callers]`, `entrada<-ra=chamadas`).
- `PS2X_VU1_DUMP_PROGS=1`: liga o inventário. Saída em `/tmp/vu1_progs`, ou no
  diretório já existente de `PS2X_VU1_PROGS_DIR`. Não combine com o
  `FAST_CHECK`: a cópia sombra contaria em dobro.
- `PS2X_VU0_AOT=1`: usa o C++ gerado dos blocos do VU0 (liga o tempo
  simplificado só no VU0). `PS2X_VU0_FAST=1` liga só o tempo simplificado.
  `PS2X_VU0_AOT_CHECK=1` roda o interpretador exato e uma cópia compilada e
  registra diferenças (`[vu0-check]`). Build: `PS2X_VU0_AOT_INC`.
- `PS2X_VU0_DUMP_PROGS=1`: o mesmo inventário para o VU0. Ligue só uma das
  duas chaves por rodada. Na missão do SOCOM: 2 blocos de 4 KB, 16 pontos de
  entrada, ~21 pares por chamada (cópias em `build/vu0_progs`, não
  versionadas).
- Para mudar o comportamento do pipeline, edite `calculatePairReadyCycle` e
  `commitReadyPipelines` em `ps2_vu1_core.cpp`.

## `PS2X_VU1_LAZY_FLAGS`

`queueFmacFlags` (`ps2_vu1_core.cpp`): nos FMAC que `tools/vu1_aot/flag_liveness.py`
marcou como sem leitor, só soma os bits sticky e não enfileira MAC. Só os blocos
compilados marcam. Referência: chave desligada, comparada pelo oráculo.

## `PS2X_VU1_SKIP_UNREAD_FLAGS`

`resolveFmacFlags` em `ps2_vu1_core.cpp`: nos FMAC marcados sem leitor, só
normaliza o resultado e não calcula MAC, status nem sticky. O atalho de faixa
normal vale para `ADD`, `SUB` e `MUL`, que arredondam uma vez. `MADD` e `MSUB`
só saem cedo (`fmacSumKeepsRange`) com resultado entre 4 * FLT_MIN e 2^127,
acumulador abaixo de 2^125 e sem cancelamento de mais de 2^21; fora disso
seguem para o caminho exato. O teste "skipUnreadFlags keeps MADD and MSUB values
when the sum cancels" (200 mil casos com cancelamento, escala mínima, máxima e
produto saturado) falha se essas margens forem afrouxadas. Referência: chave desligada, comparada pelo
teste "skipUnreadFlags clamps values..." (72 formas) e pelo oráculo
`PS2X_VU1_AOT_CHECK` (1.075.000 execuções, 0 divergências). Ligada em
`tools/pgo/socom_env.sh`.

## `PS2X_VU1_SIMD_FLAGS`

`ps2_vu1_simd_flags.cpp` (header em `include/runtime/ps2_vu1_simd_flags.h`)
calcula MAC, STATUS e sticky das quatro faixas de um FMAC de uma vez, em double.
`VU1Interpreter::resolveFmacFlags` em `ps2_vu1_core.cpp` chama e, quando recebe
`false` (resultado exatamente em `FLT_MAX`/`FLT_MIN` ou opcode fora da tabela),
segue o caminho escalar. Em `ADD`, `SUB` e `MUL` com resultado normal nem
chega ao double: o float já prova que a única flag é o sinal. Referência: chave desligada, comparada pelo oráculo e
pelo teste "SIMD flags match the exact flags in every FMAC form".

## `ps2_vu1_command_trace.cpp`

`PS2X_VU1_TRACE_COMMANDS=1` mede o tempo da thread do VU1 por comando da tabela
de saltos em `0x1798` do microprograma `0c72f450579ee02c` do SOCOM CA, e por
tipo de lote: `skinned` (tem `op80`), `clipped` (tem `op2/4/6/78/106`),
`static` e `none`. Só funciona num `.inc` gerado com `--command-trace-hook`,
que chama `vu1cmd::seePc` no laço de despacho; `VU1Interpreter::run` chama
`endProgram`, então o tempo parado entre microprogramas fica de fora. Imprime
totais acumulados em linhas `[vu1-cmd]` a cada 5 s, e em `[vu1-cmd-lists]` as 14
sequências de comandos mais caras. Cabeçalho em
`include/runtime/ps2_vu1_command_trace.h`; suíte `vu1_command_trace`.

## Caminho nativo (`ps2_vu1_native_*`)

O caminho comum de desenho do SOCOM CA em C++ comum, ligado por
`PS2X_VU1_NATIVE=1` num binário gerado com `--native-vertex-hook`. Contrato em
`include/runtime/ps2_vu1_native.h`.

| Arquivo | Comandos |
| --- | --- |
| `ps2_vu1_native_dispatch.cpp` | gancho `runNativeCommand`: escolhe o comando pelo `pc`, entrega o `XGKICK` |
| `ps2_vu1_native_variants.cpp` | comandos `12 14 16 20 22 24 28 30 32 124`: preparam `vi3`, `vi4`, `vi9` e entram nos laços de transformação, névoa, luz e limite de cor (`ps2_vu1_native_loops.h`); o `62` é a emissão com outra tag, em `ps2_vu1_native_emit.cpp` |
| `ps2_vu1_native_math.h` | aritmética comum; cada comando liga `FlushingDenormals` (FTZ e DAZ), e só o produto denormal de um MADD volta ao modo normal |
| `ps2_vu1_native_loops.h` | a metade "laço" de cada um desses quatro comandos, usada pelo comando simples e pelas variantes |
| `ps2_vu1_native_math.h` | contas do VU1 que todos usam (normalização, `MADD`, flags, `FTOI`) |
| `ps2_vu1_native_unpack.cpp` | `op94`, `op96`, `op92` (preparar vértices e normais) |
| `ps2_vu1_native_transform.cpp` | `op10` |
| `ps2_vu1_native_cull.cpp` | `op8` |
| `ps2_vu1_native_light.cpp` | `op26` |
| `ps2_vu1_native_shade.cpp` | `op18` (névoa) e `op122` (limite de cor) |
| `ps2_vu1_native_emit.cpp` | `op38`, um `XGKICK` por triângulo pela interface `PacketKicker` |
| `ps2_vu1_native_pass.cpp` | passes extras `op58` e `op46`, que terminam entrando no `op38` |

Cada comando tem um `*Cycles` que devolve o lote ao caminho compilado quando o
tamanho foge do esperado. O gancho exige `PS2X_VU1_SKIP_UNREAD_FLAGS` e
`PS2X_VU1_LAZY_FLAGS`. Todos repetem a ordem do microcódigo, inclusive os
vértices calculados além do fim, para os registradores ficarem iguais. Testes
nas suítes `vu1_native_transform`, `vu1_native_emit`, `vu1_native_shade` e
`vu1_native_pass`; a
prova é o oráculo `PS2X_VU1_AOT_CHECK=1`.

Armadilhas: o VU1 arredonda em direção a zero, então um produto que estoura vira
`FLT_MAX` e pode se cancelar no `MADD` (zero e estouro são julgados pela soma
exata em `double`); e um desvio logo após escrita de inteiro lê o valor antigo.

## `ps2_vu0_direct.cpp`

Roda as rotinas geradas por `tools/vu1_aot/direct_vu0.py` direto nos
registradores do EE (`runOnContext`) e confere contra o interpretador
(`checkAgainst`). Chamado por `executeVU0Microprogram` em `ps2_runtime.cpp`;
os auxiliares das funções geradas ficam em `runtime/ps2_vu0_direct.h`.

## Flags do VU0 em modo macro (COP2)

O código da EE gerado não passa por este interpretador. Quando uma função lê
status ou MAC do VU0 (`CFC2 vi16/vi17`), o lifter
(`ps2xRecomp/src/lib/vu0_macro_flags_codegen.cpp`) emite, depois de cada conta
FMAC, uma chamada a `ps2Vu0RecordMacFlags`
(`ps2xRuntime/include/ps2_vu0_macro_flags.h`). Funções que não leem flags saem
iguais. O SOCOM CA usa esses bits sticky no teste de guard band
(`FUN_00277fe0`): sem eles nenhuma malha era clipada, o que gerava triângulos
esticados. U e O não são modelados, e a detecção é por função: um flag escrito
numa função e lido em outra não é registrado.

Mudou o lifter: é preciso regenerar o runner (`scripts/build_socom.sh`, que roda o
`ps2_recomp` com `scripts/socom/socom-ca.toml.in`) e copiar os arquivos afetados.

## Desvio e escritas de VI em cadeia

Um desvio inteiro lê o VI de antes da instrução anterior. Quando há escritas
seguidas no mesmo registrador, ele lê o valor de antes da primeira (PCSX2,
`microVU_Analyze.inl`, `analyzeBranchVI`; só cadeias contíguas são modeladas).

O SOCOM: Combined Assault depende disso no microprograma `0c72f450579ee02c`,
em `0x1488`-`0x1498`: `IAND vi3` e `IOR vi3` antes de `IBEQ vi3` decidem se o
triângulo é emitido. Lendo o valor do meio, todo triângulo de material dupla
face caía, e os arbustos da fase `db_mountain` sumiam.

## O que pesa no tiroteio (2026-12-06)

Medido em `socom_ca_tiroteio.ps2state` contra `socom_ca_slot1.ps2state`, com
`tools/medicao/perf_threads.sh` e `tools/medicao/perf_familias.py`:

| Thread | slot1 | tiroteio |
| --- | --- | --- |
| VU1 | 6.384 amostras | 9.553 (núcleo saturado) |
| EE | 3.229 | 8.010 |
| GS | 3.760 | 3.676 |

- VU1: o que saturava era o laço de vértices `0x2BD8`, interpretado por causa
  do `ESUM`. Resolvido com `--pending-p-blocks` (`tools/vu1_aot/README.md`).
- EE: 27,3 mil chamadas de microprograma do VU0 por quadro, contra 6,4 mil no
  slot1 (`PS2X_VU0_TRACE_CALLERS`). `FUN_002ef730` sozinha faz 18,5 mil
  (2,3 mil no slot1), pelas entradas `0x70`, `0x20`, `0x10` e `0xC0` do blob
  `8551b508082255b9`; `FUN_00379990` faz outras 3,5 mil (0,4 mil no slot1). A
  cadeia é `FUN_003771e0` -> `FUN_002f0400` -> `FUN_002ef730`, que chama as
  rotinas de `0x2FE730`..`0x2FE7B4` por ponteiro de função. Ainda não se sabe
  se é animação de esqueleto, colisão ou partícula. Cada chamada paga
  `m_vu0.reset`, cópia do contexto e troca de arredondamento: é o próximo
  custo a atacar se o tiroteio voltar a cair.
- Código do jogo fora do VU0 (`FUN_*`): 1.652 amostras contra 810, 7% do total.
- GS: igual nas duas cenas.

## VU0 nativo

- `ps2_vu0_native.cpp` (`../../../include/runtime/ps2_vu0_native.h`): rotinas do
  VU0 do SOCOM CA em C++ puro. `executeVU0Microprogram` (`../ps2_runtime.cpp`)
  chama no lugar do interpretador quando o código do VU0 tem o hash esperado.
  Hoje só a entrada `0xC0` (matriz vezes ponto). Liga com `PS2X_VU0_NATIVE=1`;
  `PS2X_VU0_NATIVE_CHECK=1` roda os dois e imprime `[vu0-native-check]`. Teste:
  suíte `PS2VU0Native`.

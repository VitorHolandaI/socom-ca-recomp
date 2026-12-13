# GS (Graphics Synthesizer)

- `gs_frontend.cpp`: decodifica pacotes GIF (PACKED/REGLIST/IMAGE), mantém contextos 1/2 e despacha primitivas para o `GSRasterBackend`.
- `gs_cpu_backend.cpp` (`GSCpuBackend`): rasterizador de referência em CPU (padrão).
  `UploadImage` grava T8 e T4 uma linha por vez, sem divisão por texel; o teste
  "T8 and T4 uploads match one write per texel" compara com a escrita por texel.
- `gs_gl_backend.cpp` / `gs_gl_renderer.cpp` (`GSGlBackend`): backend OpenGL 3.3 opt-in via `PS2X_GS_BACKEND=gl`. Enfileira primitivas na `GameThread` e rasteriza em FBOs na thread de apresentação, delegando VRAM/CLUT/DMA ao `GSCpuBackend`. Aceita `PS2X_GL_SCALE=1..6` (resolução interna multiplicada na GPU; `3` = 1080p, `6` = 4K, via `include/runtime/gs/gs_gl_scale.h`), `PS2X_GL_ANISO=1..16` (mipmaps + filtro anisotrópico nas texturas RGBA), `PS2X_GL_POST=cas|fxaa|both` (pós-processamento leve na apresentação) e texturas HD por `contentKey` (`PS2X_TEX_DUMP_DIR` e `PS2X_TEX_REPLACE_DIR` via `gs_hd_textures.{h,cpp}`).
- `ps2_gs_memory.cpp` / `ps2_gif_arbiter.cpp`: layout swizzled da VRAM do PS2 e árbitro PATH1/2/3.
  Com `PS2X_GS_THREAD=1` (exige `PS2X_VU_GS_THREAD=1`) o `drain` do árbitro entrega
  os pacotes já ordenados a uma terceira thread (`VuGsChannel`), em lotes de
  cerca de 32 KB, e `processGIFPacket` roda lá. `PS2Memory::syncGsWorker` (`syncVu1Worker` mais o fence) faz
  `GifArbiter::fence` depois de esperar a VU1; teste: `ps2_gif_arbiter_tests.cpp`.

## Recorte na GPU (`PS2X_VU1_GPU_CLIP=1`, exige `PS2X_GS_BACKEND=gl`)

O clipper do microprograma do SOCOM CA custa cerca de 42% do tempo dos blocos
compilados do VU1 na cena pesada. Com a chave ligada o VU1 não recorta
(`../vu/ps2_vu1_clip_pass.cpp`) e o caminho é este:

1. `include/runtime/gs/gs_unclipped_note.h`: formato da nota. É uma tag GIF
   PACKED de registradores NOP na frente do pacote PATH1 (a marca fica onde
   estariam os REGS 8 a 15), com dois qwords por vértice: x, y, z em float
   (antes do `FTOI4`) e a distância com sinal a cada um dos cinco planos do
   clipper do jogo. Um GS que não conhece a nota ignora os NOPs.
   `fitsFixedPoint` diz se o vértice cabe no `XYZF2`.
2. `gs_frontend.cpp`: `processGIFPacket` reconhece a tag (`isNoteTag`),
   `writeRegisterPacked` guarda os qwords e `applyUnclippedNote` (chamada no
   `vertexKick`) copia as distâncias para `GSVertex::clipDistance`. O vértice
   é marcado `unclipped` quando não cabe no ponto fixo ou está fora de algum
   plano; x, y, z só são trocados pelos floats quando ele não cabe. Vértice
   que cabe mantém o valor do pacote e cai no mesmo pixel de antes.
3. `gs_gl_backend.cpp`: `ShouldCullTriangle` não aplica os descartes de
   `q <= 0` e de vão grande nesses triângulos (`needsGpuClip`, que exige `q`
   normal nos três vértices para `1 / q` ser finito). Triângulo com os três
   vértices fora de um mesmo plano (`outsideOnePlane`) é descartado antes de
   buscar textura; o VU1 já não manda esses, a checagem fica para nota que
   venha por outro caminho.
4. `include/runtime/gs/gs_unclipped_clip_space.h` e
   `GSGlRenderer::EmitUnclippedTriangle`: o triângulo sai com `w = 1 / q`,
   posição e `s`, `t` multiplicados por `w`. O shader usa `gl_Position.w` e
   escreve as cinco distâncias em `gl_ClipDistance`, então a GPU recorta nos
   mesmos planos do jogo (o próximo e os quatro que passam pelo olho, que
   mudam por lote) e interpola. A profundidade vem de `vDepthTimesW *
   gl_FragCoord.w`, que é o z linear na tela mesmo com vértice atrás da câmera.

Triângulo com os três vértices dentro do ponto fixo e dos planos segue o
caminho antigo, sem mudança. `PS2X_TRACE_GPU_CLIP=1` imprime quantos triângulos
foram para a GPU recortar e os primeiros deles. O backend em CPU não entende
`unclipped`; com ele a chave desenha lixo. Testes:
`ps2xTest/src/ps2_gs_unclipped_tests.cpp` (nota, faixa do ponto fixo, conta do
espaço de recorte e o frontend com um backend falso que grava os lotes).

`PS2X_GL_DUMP_PPM=<arquivo>` grava um quadro só (ou vários se `PS2X_GL_DUMP_PPM_FRAME` receber uma lista separada por vírgulas, gerando `<arquivo>.<n>.ppm`); por padrão grava o décimo quadro com mais de 100 comandos, e com `PS2X_GL_DUMP_PPM_FRAME=<n>` grava o(s) quadro(s) apresentado(s) indicado(s), o que serve para telas leves como menus e avisos.

Conferência visual (headless, `PS2X_GL_DUMP_PREFIX`, quadros 120 a 123 depois
do savestate): em `slot1`, `mission_start` e `bushes_before` a diferença entre
chave desligada e ligada ficou em até 135 pixels de 286.720 com tolerância de
6%, abaixo dos 159 que dois quadros seguidos do mesmo binário já diferem.

FPS medido em 2026-12-06 no `slot1`, mesmo binário (`build/pgo_clip`, perfil
treinado com a chave desligada), pares alternados em headless com
`taskset -c 0-3`, mediana de 6 rodadas por lado, já com o descarte no VU1 dos
triângulos fora de um mesmo plano:

| Limitador do jogo | Desligada | Ligada | Pares com a ligada na frente |
| --- | --- | --- | --- |
| 30 (padrão) | 28,42 | 30,00 | 5 de 6 (um empate em 30) |
| 60 | 29,54 | 42,65 | 6 de 6 |

Com o limitador em 30 a ligada ficou no teto nas seis rodadas (velocidade do
jogo 0,999x) e a carga da thread VU1+GS caiu de 87% para cerca de 50 a 56%.
Com o limitador em 60 duas rodadas desligadas (38,70 e 34,16) subiram no meio
da medição, sinal de que a cena mudou; sem elas a mediana desligada é 28,73.

Antes do descarte o ganho era de 1 FPS (28,31 contra 27,18): cerca de 90% do
que chegava ao clipper era triângulo fora de um mesmo plano, que o clipper do
jogo jogava fora e a passagem direta mandava inteiro ao GS, uma vez por passe
de textura. A carga da thread do GIF ia de 23% para 39% e comia o que o VU1
economizava; com o descarte ela voltou a 22%.

`perf` por thread depois do descarte (`tools/medicao/perf_threads.sh`, 20 s,
`cycles:u`, as duas rodadas a 30 FPS, então as amostras se comparam direto):

| Amostras | Desligada | Ligada |
| --- | --- | --- |
| `GameThread` (EE e VU1) | 11.898 | 9.617 |
| thread principal (GS e GIF) | 5.064 | 5.087 |
| `commitReadyPipelines` | 1.471 | 852 |
| `classifyFmacSimd` | 913 | 550 |
| `gsHashTextureSource` | 1.012 | 1.002 |
| `progressXgkick` | 353 | 465 |
| `passClipperThrough` + `planeDistances` | 0 | 24 |

O GS não paga mais nada pela chave e o `gsHashTextureSource` voltou ao nível
da desligada. O `progressXgkick` subiu um pouco e segue pequeno.

Build PGO limpo treinado com a chave ligada (`TRAIN_ENV`, em
`build/pgo_clip_on`) contra o perfil treinado sem ela, e o mesmo binário com
`PS2X_VU1_DIRECT_STORE=1` (patch ainda sem commit no checkout principal,
aplicado só para esse build): seis rodadas alternadas, limitador em 60, chave
ligada nas três. Medianas 41,82 (perfil antigo), 40,92 (perfil novo) e 42,79
(perfil novo com `DIRECT_STORE`). Dentro de uma rodada as três ficam a até
2,6 FPS uma da outra em quatro das seis; entre rodadas o número anda de 39 a
49 nas três juntas. Nenhuma diferença que essa medição consiga separar.

Em tiroteio (`socom_ca_tiroteio.ps2state`, binário `build/pgo_clip_on`, seis
pares, limitador em 30): mediana 24,01 desligada (23,30 a 24,84) e 27,02
ligada (25,26 a 29,50), ligada na frente nos seis pares. A imagem dos quatro
quadros depois do savestate difere em menos de 1 pixel. A carga `VU1+GS` fica
perto de 88% nos dois casos: nessa cena a thread do VU1 continua sendo o
limite mesmo com a chave, que sozinha não segura os 30. O que segurou foi
tirar do interpretador o laço de vértices `0x2BD8` do VU1
(`--pending-p-blocks`, em `tools/vu1_aot/README.md`): com as duas coisas o
tiroteio fica em 30,00 (29,83 a 30,00 em seis rodadas).

Falta medir andando pelo mapa.

## Cache de textura por conteúdo

`gs_texture_source.cpp` (header em `include/runtime/gs/`) calcula o hash das
páginas de VRAM e do CLUT que uma textura lê. `gs_cpu_backend.cpp` usa esse
valor em `getOrDecodeTexture` e em `ComputeTextureKey` (chave do backend GL).
Ligado por `PS2X_GS_TEX_SOURCE_HASH=1`; sem a chave, qualquer escrita na VRAM
descarta todas as texturas. `PS2X_TRACE_TEXCACHE=1` conta reusos e
decodificações. Teste: `ps2xTest/src/ps2_gs_texture_source_tests.cpp`.

`include/runtime/gs/gs_source_stamp_memo.h` (`GsSourceStampMemo`): usado por
`GSCpuBackend::memoizedSourceStamp`. Guarda o hash dos texels (muda com escrita
na VRAM) separado do hash da paleta (muda com carga de CLUT).


## Paleta na GPU (`PS2X_GL_PALTEX=1`)

Com a chave ligada, texturas T8/T4 não são mais expandidas para RGBA8 na CPU.
`GSGlBackend::AttachPalettedTexture` (`gs_gl_backend.cpp`) pede a
`GSCpuBackend::DecodeTextureIndices` (`gs_cpu_backend.cpp`) os índices de 8 bits
(1 byte por texel) e uma paleta de 256 entradas já com CLUT/CSA/TEXA aplicados
(a mesma `lookupClutFast` do caminho RGBA). Os dois sobem para o
`GSGlRenderer` como texturas separadas (`GL_R8UI` e `256x1 RGBA8`), ambas na
tabela `m_textures`, com chaves de conteúdo próprias; por isso o descarte LRU e
o controle de chaves já enviadas do backend valem para elas.

O fragment shader faz o lookup por texel (`fetchSourceTexel`), antes do `mix()`
bilinear, então o resultado é idêntico ao RGBA8. Chave desligada: nada muda.
Teste: `tools/medicao/suites.sh gs_texture_source` (paleta[índice] igual ao
decode RGBA para T8/T4, CT32/CT16, CSA 0/3).

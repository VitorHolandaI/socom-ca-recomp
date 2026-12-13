# tools/pgo

Gera o runner mais rápido do SOCOM CA: PGO sobre `ps2_runtime` e `ps2_iop`,
com o AOT do VU1 em blocos mistos. Não muda código do jogo.

- `build_pgo_runner.sh`: ponto de entrada (`SOCOM_CCACHE=1` liga o ccache). Gera o `.inc` com
  `../vu1_aot/generate.py --interpret-unliftable`, compila instrumentado, joga
  90 s sozinho, fecha a janela e recompila com o perfil.
  `VU1_GENERATE_FLAGS=--fmac-lanes` repassa opções extras ao gerador (ver
  `../vu1_aot/README.md`). O runner de `build/pgo_clip_on` usa
  `--fmac-lanes --clip-pass-hook --pending-p-blocks`.
  `PGO_BUILD=<pasta>` e `AOT_INC=<arquivo.inc>` trocam o destino, para comparar
  dois geradores sem sobrescrever `build/pgo_best`.
  `TRAIN_HEADLESS=1` treina com `PS2X_HEADLESS=1` e encerra o jogo por SIGTERM,
  sem abrir janela nem depender do `hyprctl`. `TRAIN_ENV="PS2X_VU1_GPU_CLIP=1"`
  liga chaves a mais nas duas rodadas de treino.
  `PGO_SKIP=1` pula treino e perfil: compila as libs sem PGO e religa
  `ps2EntryRunner_plain`, para iterar em código novo (segundos por volta).
  A etapa de uso do perfil leva `-fprofile-correction`: os contadores vêm de
  várias threads e sem ela o GCC às vezes aborta com "profile data is not
  flow-consistent".
- `rebuild_runner_units.py`: chamado pelo `relink` do script acima. Os objetos
  do runner vêm prontos de `build/fast`; ele recompila em `PGO_BUILD` só as
  unities de `STALE_SOURCES` contra os headers do checkout atual, e o link usa
  esses objetos. Entram hoje: `src/main.cpp` (cria o `PS2Runtime` na pilha; com
  o tamanho antigo o sintoma foi o GLFW dizendo que `DISPLAY` não existe,
  seguido de segfault) e as funções que leem `PMFHL.LW`
  (`ps2xRuntime/include/runtime/ps2_pmfhl.h`). Ao mudar um macro ou inline que
  o código gerado usa, acrescente a função na lista. Teste:
  `test_rebuild_runner_units.py`
  (`python3 -m unittest test_rebuild_runner_units` nesta pasta).
- `rewrite_parallel_multiply.py`: usado pelo anterior na cópia de
  `FUN_00672a08` (distância acústica do reconhecimento de voz). Troca os
  blocos `pmulth`/`phmadh` do gerador antigo por `PS2_PMULTH`/`PS2_PHMADH`; a
  cópia fica em `PGO_BUILD` e o `FUN_*.cpp` original não muda. Recusa o arquivo
  se o formato não bater. Teste: `test_rewrite_parallel_multiply.py`.
- `socom_env.sh`: caminhos (`SOCOM_ELF`, `SOCOM_ISO`, `SOCOM_CD_ROOT`,
  `SOCOM_STATE`) e as chaves `PS2X_*`. Usado pelos dois scripts.
  Inclui `PS2X_GUEST_FRAME_COUNTER=0x78CBD0`, o contador de voltas do loop do
  SOCOM CA NTSC-U: com ele o overlay mostra o FPS do jogo e não os eventos
  FINISH, que são o dobro (`../medicao/README.md`).
- `gcov_exit.c`: só no binário de treino; grava o perfil antes do `_Exit` do
  `src/main.cpp`.
- `play.sh`: abre o jogo com o binário pronto.

Pré-requisitos: runner já compilado em `build/fast` (os objetos são religados),
blob e `inventory.json` em `build/vu1_progs` (`PS2X_VU1_DUMP_PROGS=1`), Ninja e
Hyprland (para fechar a janela no treino).

    tools/pgo/build_pgo_runner.sh && tools/pgo/play.sh

Saídas em `build/pgo_best` (não versionado). Refaça o treino depois de mudar o
runtime. Para validar, rode o jogo com `PS2X_VU1_AOT_CHECK=1`.

`PGO_GAME_CODE=1` leva o perfil também ao código recompilado do jogo: o ninja
compila o `ps2EntryRunner` inteiro em `PGO_BUILD` (não usa `RUNNER_OBJECTS` na
ligação) e o build demora muito mais. Experimental, desligado por padrão.

- `aot_sources.sh`: gera o C++ dos microprogramas (`generate_aot`) e, sem gravação,
  extrai os programas do ELF (`ensure_vu_programs`). Usado por
  `build_pgo_runner.sh`, `scripts/build_socom.sh` e `scripts/optimize_socom.sh`.

# tools/medicao

Scripts que medem e validam o runner do SOCOM CA depois de montado por
`../pgo`. Usados para a thread VU1+GS (`PS2X_VU_GS_THREAD`). Nenhum altera o
jogo. Saídas em `build/medicao` (`MEDICAO_OUT` muda o destino), não
versionadas.

| Arquivo | Uso | O que faz e com quem conversa |
| --- | --- | --- |
| `env_medicao.sh` | incluído pelos outros | carrega `../pgo/socom_env.sh` e define `OUT` |
| `ab_fps.sh` | `ab_fps.sh rotulo 60 [VAR=v]` | FPS parado no savestate, lendo `[perf] FPS` do log |
| `velocidade.sh` | `velocidade.sh rotulo [VAR=v] [ALVO_FPS=60]` | chama `velocidade.py` com `uv` e numpy; `RUNNER_BIN` troca o binário |
| `velocidade.py` | via `velocidade.sh` | abre o jogo como filho, lê a RDRAM por `/proc/pid/mem`; com `PS2X_HEADLESS=1` fecha por SIGTERM em vez do `hyprctl` |
| `pares.sh` | `pares.sh 6 off:"" on:"PS2X_VU1_GPU_CLIP=1"` | alterna as configurações rodada a rodada chamando `velocidade.sh` com janela (`SOCOM_HEADLESS=1` tira), com `taskset -c 0-3`; `RUNNER_BIN=...` dentro das variáveis troca o binário de um lado |
| `bateria.sh` | `bateria.sh [rodadas]` | bateria autônoma sem supervisão: alterna 9 configurações (núcleos, threads VU1/GS, GPU clip, VU1 nativo, escala) por rodada, escreve `info.txt` (CPU, runner, commit), `linhas.txt`, `resumo.txt` (medianas) e `perf_base.txt` em `BATERIA_OUT`; reaproveita `velocidade.sh`, `resumo_pares.py` e `perf_threads.sh`; as variações ficam no array `CONFIGS` |
| `resumo_pares.py` | via `pares.sh` | lê as linhas do `velocidade.py` e imprime mediana, mínimo e máximo por configuração; teste em `test_resumo_pares.py` (`python3 -m unittest test_resumo_pares` nesta pasta) |
| `fatias_fps.py` | `python3 fatias_fps.py jogo.log "alvo 60 ligado"` | percentual do tempo em cada faixa de FPS de uma sessão, com médio, mínimo e máximo; teste em `test_fatias_fps.py` |
| `foto_headless.sh` | `foto_headless.sh rotulo [VAR=v]` | roda sem janela com `PS2X_GL_DUMP_PREFIX`, espera os 4 quadros (120 a 123 depois do savestate) e converte para `foto_<rotulo>_N.png` em `OUT` |
| `perf_threads.sh` | `perf_threads.sh rotulo [VAR=v]` | sem janela: espera 35 s, amostra 20 s com `perf record -e cycles:u` e imprime o tempo por thread e os símbolos do topo; guarda `perf_<rotulo>.data` em `OUT` |
| `perf_familias.py` | `python3 -I perf_familias.py ../../build/medicao/perf_<rotulo>.data` | lê um `perf.data` do `perf_threads.sh` e soma as amostras por thread e por parte do emulador (jogo, VU, VIF/GIF, GS, runtime); teste em `test_perf_familias.py` |
| `mapa_vu1.py` | `python3 -I mapa_vu1.py amostras.txt <runner> <vu1_program.inc>` | divide o tempo da thread do VU1 por tipo de trabalho, função auxiliar e bloco do microprograma (`bb_XXXX`), usando `addr2line` no runner; as amostras vêm de `perf script -F tid,ip,sym,dsoff`, sem cadeia de chamadas (o `perf_event_paranoid=2` não deixa), então o custo das auxiliares não é atribuído a um bloco; teste em `test_mapa_vu1.py` |
| `wav_nivel.py` | `python3 -I wav_nivel.py ../../build/medicao/audio.wav [--exige-som]` | lê o WAV de `PS2X_DUMP_AUDIO_WAV` e imprime duração, pico, RMS, segundos com som e fração estourada; `--exige-som` sai com 1 se for tudo silêncio; teste em `test_wav_nivel.py` |
| `som_headless.sh` | `som_headless.sh rotulo segs [VAR=v]` | roda sem janela do boot por `segs` segundos gravando `audio_<rotulo>.wav` (`PS2X_DUMP_AUDIO_WAV`), com `QUADROS=n1,n2,...` gerando PNGs via `PS2X_GL_DUMP_PPM_FRAME` |
| `mouse_virtual.py` | `python3 -I mouse_virtual.py --no-arquivo no.txt 5000:0,0 2000:6,0` | cria um mouse `uinput` só com `REL_X`/`REL_Y` (sem botão o udev não o trata como mouse e o cursor do desktop não mexe), grava o `/dev/input/eventN` no arquivo e toca os trechos `<ms>:<dx>,<dy>` a `--hz` relatórios por segundo; precisa de escrita em `/dev/uinput`; teste em `test_mouse_virtual.py` |
| `mira_headless.sh` | `mira_headless.sh rotulo segs 15000:0,0 8000:6,0 [-- VAR=v]` | sobe o `mouse_virtual.py`, roda sem janela a partir do savestate com `PS2X_PC_CONTROLS=1 PS2X_MOUSE_AIM=20 PS2X_TRACE_MOUSE=1`, lendo só esse mouse (`PS2X_EVDEV_DEVICE`) e sem exigir foco (`PS2X_PAD_IGNORE_FOCUS=1`); log em `mira_<rotulo>.log`, fotos com `QUADROS=n1,n2`; `PS2X_LOAD_STATE=` depois do `--` parte do boot |
| `diff_fotos.sh` | `diff_fotos.sh rotuloA rotuloB` | conta os pixels diferentes entre duas séries do `foto_headless.sh` (`magick compare`, tolerância de 6%) |
| `andar.sh` | `andar.sh rotulo [VAR=v]` | foca a janela, anda com W e fotografa; aborta sem foco |
| `suites.sh` | `suites.sh vif1_async ps2_vu1 gs_texture_source gif_arbiter cpu_affinity` | liga uma binária só com as suítes pedidas; `BUILD_DIR` aponta para um build com sanitizer |
| `suites_main.cpp` | via `suites.sh` | `main` dessa binária; suíte nova entra aqui (`vu1_fmac_lanes` testa `ps2_vu1_fmac_lanes.h`; `vu1_clip_pass` e `gs_unclipped` testam `PS2X_VU1_GPU_CLIP`; `guest_frame_meter` testa `runtime/ps2_guest_frame_meter.h`; `vu1_interpreted_trace` e `vu0_caller_trace` testam os rastreadores de `src/lib/vu`; `ps2_spu2` testa o SPU2 de `ps2xIOP/src/emulator/core`, `ps2_spu2_output` a fila e o WAV de `runtime/ps2_spu2_output.h`, `ps2_pad_autocross` as fases de `runtime/ps2_pad_autocross.h`, `ps2_pad_script` o roteiro `PS2X_PAD_SCRIPT` (`walk*N` empurra o analógico esquerdo para a frente), `vu1_command_trace` o medidor por comando do VU1, `ps2_pc_controls` a escala de ritmo e anti-deadzone de `runtime/ps2_pc_controls.h`, `ps2_mouse_aim` o saldo de mira de `runtime/ps2_mouse_aim.h`, `ps2_evdev_input` o leitor de `/dev/input` de `runtime/ps2_evdev_input.h` (usa FIFOs em `/tmp` no lugar dos nós), `ps2_mic` o ring buffer e dispositivo de microfone de `runtime/ps2_mic.h` e `iop_printf_format` o printf do IOP, `ps2_vblank_pacing` a agenda de vblank de `runtime/ps2_vblank_pacing.h` e as suítes `vu1_native_*` o caminho nativo de `src/lib/vu`) |
| `religar_pgo.sh` | `religar_pgo.sh nome` | religa o runner com as libs atuais, sem treinar |

Os scripts sem janela (`pares.sh`, `foto_headless.sh`, `diff_fotos.sh` e o
`velocidade.sh` com `PS2X_HEADLESS=1`) só precisam de `uv` e do ImageMagick, e
são o caminho normal de validação. `ab_fps.sh` e `andar.sh` abrem uma janela
e precisam de Hyprland (`hyprctl`), `wtype`, `grim` e `jq`. Compare sempre
pares alternados (desligado, ligado): o FPS oscila com o que mais estiver
rodando no PC.

`velocidade.py` depende de endereços do savestate da missão: `0x78CBD0`
(voltas do loop principal), `0x78CBDC` (dt em segundos), `0x78CBE0` (soma
do dt) e `0x6A1078` (alvo de FPS, que `ALVO_FPS` sobrescreve só na RAM do
processo).

O `FPS` do overlay e do log (`[perf] FPS`, lido pelo `ab_fps.sh`) é o do
jogo quando `PS2X_GUEST_FRAME_COUNTER` aponta para o contador de voltas do
loop principal; o `../pgo/socom_env.sh` já liga com `0x78CBD0` e a linha sai
como `FPS: 29.5 game`. Sem a variável o runtime conta eventos FINISH do GS
(`FPS: 59.0 finish`), que no SOCOM são 2 por volta porque ele nunca troca o
DISPFB. O campo `finish N/s` do fim da linha continua sendo o FINISH cru, e é
ele que o `velocidade.py` mostra como `FINISH/s`. A janela é de 500 ms, então
o número anda em passos de 2 FPS e o `abaixo30` do `ab_fps.sh` conta qualquer
janela com 14 voltas. Conferido em 2026-12-06 no `slot1`: 28,90 no log contra
28,96 lido da RAM pelo `velocidade.py` na mesma rodada.

## Som sem janela

    PS2X_HEADLESS=1 PS2X_LOAD_STATE= PS2X_PAD_AUTOCROSS=continue \
    PS2X_DUMP_AUDIO_WAV=$PWD/build/medicao/audio_boot.wav PS2X_SPU2_TRACE=1

com as chaves de `../pgo/socom_env.sh`: o boot passa do aviso de memory card,
chega no menu CAMPAIGN em uns 20 s e o WAV sai com os sons de menu. Depois
`wav_nivel.py --exige-som` diz se houve som. Com savestate o WAV sai mudo: o
estado do IOP não é salvo (`ps2xIOP/src/emulator/core/README.md`).
`PS2X_GL_DUMP_PPM=<arquivo> PS2X_GL_DUMP_PPM_FRAME=<n1,n2,...>` fotografa os quadros pedidos (um quadro gera `<arquivo>`; lista gera `<arquivo>.<n>.ppm`), para conferir em que tela o boot está. `PS2X_PAD_SCRIPT` aceita uma sequência cronometrada de botões para navegar menus e atirar em headless.

## Mira do mouse sem janela

    export SOCOM_STATE=<savestate em jogo>
    RUNNER_BIN=$PWD/build/audio_dev/ps2EntryRunner_plain QUADROS=250,650 \
        tools/medicao/mira_headless.sh teste 55 16000:0,0 8000:6,0 40000:0,0

O log traz uma linha `[mouse]` por amostra com movimento (contagens do evdev,
do Raylib, a fonte usada e o stick) e uma `[mouse:pad]` por socket do
`libpad2` que recebeu stick fora do centro. O SOCOM abre dois sockets na
porta 0: os dois precisam aparecer com a mesma quantidade de linhas. As fotos
de antes e depois do trecho com movimento mostram se a câmera virou.

## Upscale de texturas HD offline

    python3 tools/medicao/upscale_hd_textures.py build/medicao/tex_dump build/medicao/tex_hd_4x --scale 4

Converte os PNGs gerados por `PS2X_TEX_DUMP_DIR` em `4x` preservando o canal alpha PS2 (`0..128`), usando `realesrgan-ncnn-vulkan` (no `PATH` ou em `build/tools/realesrgan/realesrgan-ncnn-vulkan`, modelo padrão `realesrgan-x4plus`, ignorando texturas `> --max-input-dim 512` ou `< 8` px) apenas no RGB e mantendo o alpha separado, ou `Lanczos` + `UnsharpMask` via Pillow como fallback. Depois passe `PS2X_TEX_REPLACE_DIR=$PWD/build/medicao/tex_ai_4x`.

## Qual binário o jogador abre

`testar.sh`, `play_socom_hd.sh` e `socom_launcher.sh` abrem
`build/pgo_atual/ps2EntryRunner_use`, resolvido por `runner_jogo.sh`
(`RUNNER_BIN` troca). `montar_jogo.sh` compila esse binário com PGO, treinando
sem janela no tiroteio; rode depois de mudar código, senão o jogo abre a versão
antiga (os scripts avisam). Em 2026-12-08, no tiroteio e sem janela, o mesmo
código mediu 24,3 FPS sem PGO e 30,0 com PGO (mediana de 3 pares). Teste:
`python3 -m unittest test_runner_jogo` nesta pasta.

`play_socom_hd.sh` (e por ele `testar.sh`) e `socom_launcher.sh` ligam o caminho
nativo de vértices do VU1 (`PS2X_VU1_NATIVE`); `PS2X_VU1_NATIVE=0` o desliga.

## Jogar direto na missão

`testar.sh [tiroteio|missao]` abre a janela já carregada (padrão `tiroteio`), em
16:9 e com controles de PC, via `play_socom_hd.sh`. Copia o estado escolhido para
`build/medicao/teste.ps2state`, que é o alvo de `F1` (salvar) e `F2`
(recarregar), então os originais não mudam. `PS2X_WIDESCREEN=0` volta ao 4:3.
Savestate carrega sem som: o estado do IOP/SPU2 não é salvo.

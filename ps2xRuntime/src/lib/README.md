# ps2xRuntime/src/lib

O runtime do lado do EE: memória, escalonador, GS, VU, VIF, pad, som e a ponte
com o IOP. As funções recompiladas do jogo (`../runner/FUN_*.cpp`, nunca
editadas à mão) chamam o que está aqui. As subpastas `gs/` e `vu/` têm README
próprio. Este arquivo cobre só o som e o pad automático, que é o que este fork
documentou até agora; o resto da pasta vem do projeto original sem README.

## Som: do SPU2 emulado até a placa

O chip é emulado em `ps2xIOP/src/emulator/core` e não conhece o host. O
caminho dos frames:

1. `ps2_iop_host.{h,cpp}` (`PS2IopHostAdapter`): implementa
   `IopHost::audioFrameSink()`. Devolve o `Spu2FrameOutput` do
   `PS2AudioBackend` quando alguém está ouvindo (`listening()`), senão
   `nullptr`, e aí o SPU2 não mixa nada.
2. `ps2_spu2_output.cpp` + `../../include/runtime/ps2_spu2_output.h`
   (`Spu2FrameOutput`): recebe os frames na thread da emulação
   (`submitFrames`), grava no WAV se pedido e enfileira para a placa. A fila
   guarda até 0,2 s, só começa a tocar com 50 ms acumulados e toca até 1% mais
   rápido ou mais devagar para ficar nesse nível, porque o relógio emulado e o
   da placa nunca batem exatamente. Fila cheia descarta o som mais antigo;
   fila vazia vira silêncio até juntar 50 ms de novo. Não inclui Raylib.
3. `ps2_spu2_wav_dump.cpp` + `../../include/runtime/ps2_spu2_wav_dump.h`
   (`Spu2WavDump`): o arquivo de `PS2X_DUMP_AUDIO_WAV`. Reescreve o cabeçalho
   a cada segundo gravado, porque o runner sai por `_Exit`.
4. `ps2_audio.cpp` (`PS2AudioBackend`): dono do `Spu2FrameOutput` e do
   `AudioStream` do Raylib (48 kHz, 16 bits, estéreo, buffer de 512 frames).
   `startSpu2Stream()` registra o callback que chama `pullFrames` na thread do
   dispositivo. O resto do arquivo é o backend antigo de VAG por HLE.
5. `ps2_runtime.cpp`: na inicialização abre o dispositivo e chama
   `startSpu2Stream()`, e inicia o WAV se a chave existir. No destrutor para o
   stream antes de fechar o dispositivo.

Chaves:

| Chave | Efeito |
| --- | --- |
| `PS2X_AUDIO=0` | não abre o dispositivo de som; o SPU2 segue respondendo registradores e IRQs sem mixar |
| `PS2X_HEADLESS=1` | idem, e sem janela |
| `PS2X_DUMP_AUDIO_WAV=<arquivo>` | grava a saída do SPU2 em WAV; funciona sem janela e liga a mixagem só enquanto grava |
| `PS2X_DUMP_AUDIO_WAV_SECONDS=<n>` | duração do WAV, 1 a 3600, padrão 60 |

Conferir o WAV: `tools/medicao/wav_nivel.py`. Testes: suíte `ps2_spu2_output`
(`ps2xTest/src/ps2_spu2_output_tests.cpp`).

Limite conhecido: savestate não guarda o IOP nem o SPU2, então sessão aberta
com `PS2X_LOAD_STATE` (ou F2) fica sem som. O som funciona em sessão que veio
do boot.

## Pad automático e roteiro de entrada

- `../../include/runtime/ps2_pad_autocross.h` decide quais botões `PS2X_PAD_AUTOCROSS` aperta a cada tick do laço do host; `ps2_runtime.cpp` aplica com `ps2_stubs::setPadOverrideState`. Qualquer valor aperta X a cada 90 ticks; `continue` faz Esquerda, solta, X, solta (3 ticks cada), passando do aviso de memory card até o menu CAMPAIGN. Teste: suíte `ps2_pad_autocross`.
- `ps2_pad_script.cpp` + `../../include/runtime/ps2_pad_script.h` executam `PS2X_PAD_SCRIPT` (sequência cronometrada de botões, esperas `w<ticks>`, repetições `<btn>*<ticks>` e `walk`, que empurra o analógico esquerdo para a frente) para navegar menus, andar e atirar sem janela. Teste: suíte `ps2_pad_script`.

## Controles de PC (`PS2X_PC_CONTROLS=1`, `PS2X_PACE_METER=1`)

- `../../include/runtime/ps2_pc_controls.h` guarda o estado de ritmo contínuo (`moveScale` `0.25` a `1.00`, passo `±0.10` no scroll `REL_WHEEL`), normalização diagonal (`0.7071`), override de corrida com `Shift`, *anti-deadzone* de `18%` na mira do mouse e `paceMeterAlpha` (auto-fade após `1,5 s` em `100%`). Teste: suíte `ps2_pc_controls`.
- `ps2_evdev_input.cpp` + `../../include/runtime/ps2_evdev_input.h` (`ps2_evdev::EvdevInput`): lê teclas, botões, movimento e rodinha direto de `/dev/input/event*`, porque o Raylib sob XWayland perde teclas. Só `Kernel/Stubs/Pad.cpp` o usa. Relê a pasta a cada 2 s, então mouse plugado com o jogo aberto passa a valer e nó que sumiu é fechado (soltando as teclas). Cada clique da rodinha chega do kernel como `REL_WHEEL` e `REL_WHEEL_HI_RES`; o nó que manda a alta resolução é contado só por ela. `PS2X_EVDEV_DEVICE=/dev/input/eventN` limita a leitura a um nó (teste com `tools/medicao/mouse_virtual.py`), `PS2X_DISABLE_EVDEV=1` desliga. Teste: suíte `ps2_evdev_input`.
- `../../include/runtime/ps2_mouse_aim.h` (`MouseAimBudget`): guarda as contagens do mouse como saldo e devolve o stick direito sem consumir; o saldo é pago pelo tempo decorrido. O SOCOM abre dois sockets `libpad2` na porta 0 e o laço do host amostra a 60 Hz com o jogo a 30: antes o primeiro socket levava todo o movimento e o jogo lia o outro, parado. `PS2X_MOUSE_AIM=<n>` são as contagens por quadro de 60 Hz que seguram o stick no fim do curso (padrão 10; maior deixa a mira mais lenta). Movimento mais rápido que o stick continua virando por no máximo 0,10 s e o excesso é descartado, para a câmera não passar do ponto depois que a mão parou. Teste: suíte `ps2_mouse_aim`.
- `Kernel/Stubs/Pad.cpp`: atrás de `PS2X_PC_CONTROLS=1`, lê `REL_WHEEL` e botões do mouse (`BTN_LEFT`/`R1` com trava mínima de `50 ms` para cliques rápidos, `BTN_RIGHT` alterna zoom `0 -> 1 -> 2 -> 0` via pulsos `Up`/`Down` em `AdsHoldToToggle` e reduz a sensibilidade do mouse em `50%` no nível 1 e `25%` no nível 2 via `PS2X_ADS_SENS` — `PS2X_ADS_LEVELS=1` limita a 1 nível e `PS2X_ADS_HOLD=1` volta ao modo segurar — `BTN_MIDDLE`/`Circle`, `BTN_SIDE`/`R3` recarregar, `BTN_EXTRA`/`Triangle` postura) + layout tático do perfil Default do SOCOM (`WASD`, `Shift`, `C` emite pulso curto de `0,06 s` para agachar/levantar sem deitar, `Ctrl`/`V` deitam, `Espaço` pula, `Q`/`E` inclinar esquerda/direita, `R` recarregar, `F` ação, `B` segura `L3` por `0,35 s` para o `PressHold` de modo de tiro, `M` TACMAP, `TAB`/`Backspace` voltar/comando, `ESC`/`Enter` menu/pause, `H`/`F6` via evdev troca o ombro da câmera).
- `ps2_runtime.cpp`: chama `SetExitKey(KEY_NULL)` para `ESC` não fechar o emulador, trava o cursor em modo janela (`F8` alterna), e desenha a régua vertical de ritmo + indicador `CAM R`/`CAM L`/`CAM C` quando `PS2X_PACE_METER=1`. O movimento e a rodinha vistos pelo Raylib ficam na fila de `ps2_pc_controls.h` e o `Pad.cpp` só os usa enquanto o evdev não entregou nenhum evento de ponteiro, para o mesmo movimento não contar duas vezes.
- `../../include/runtime/ps2_gamepad_mappings.h`: linhas de mapeamento SDL para controles que o GLFW não conhece (hoje o clone xpad `2f24:008f`), mais o que vier em `SDL_GAMECONTROLLERCONFIG`. `ps2_runtime.cpp` registra com `SetGamepadMappings` ao abrir a janela; `Kernel/Stubs/Pad.cpp` lê o controle e soma teclado e mouse por cima. Sem mapeamento o pad aparece como presente mas tudo fica solto. Teste: suíte `ps2_gamepad_mappings`.
- `../../include/runtime/ps2_widescreen.h`: o SOCOM CA já tem "Wide Screen" anamórfico (menu Options > Video > Display Mode), que troca dois floats (`0x0077FBE8`, `0x0078CBE8`) de `1.0` para `0.75` e espera a TV esticar. `ps2_runtime.cpp` lê esses floats e apresenta em 16:9; em 4:3 o desenho não muda. `PS2X_WIDESCREEN=1` liga o modo do jogo sem passar pelo menu e abre a janela em 16:9. Só age depois que o game override `socom-ca-widescreen` (em `game_overrides.cpp`) reconhece o ELF. Teste: suíte `ps2_widescreen`.
- `ps2_socom_memcard.cpp` + `../../include/runtime/ps2_socom_memcard.h`: memory card do SOCOM CA, game override registrado em `game_overrides.cpp` e ativo só com `PS2X_MC_IMAGE=<arquivo>` (`scripts/play_socom.sh` já passa). O `libmc2` do jogo faz FAT e diretórios no lado EE; aqui são trocadas só as funções de baixo (`0x1A8AA0`-`0x1A98F0`: socket, presença, geometria, relógio, ler/gravar página, apagar bloco), que falariam com o `MC2_D.IRX` e o SIO2, não emulado. Só o slot 1 (porta DBC `2`) tem cartão. O estado dos sockets fica na tabela do próprio jogo (`0x9306C8`), então sobrevive a save state. Teste: suíte `PS2SocomMemcard`.
- `ps2_memcard_image.cpp` + `../../include/runtime/ps2_memcard_image.h` (`MemcardImage`): o arquivo do cartão, 16384 páginas de 512 bytes sem ECC. Cria um cartão apagado se não existir e recusa qualquer arquivo de outro tamanho. Usado só por `ps2_socom_memcard.cpp`.
- `ps2_shoulder_camera.{h,cpp}`: game override do SOCOM CA, registrado em `game_overrides.cpp` e ativo só com `PS2X_PC_CONTROLS=1`. Envolve a função do jogo `0x29F710` (posicionamento da câmera em 3ª pessoa) e soma o lateral no `x` do vetor local recebido em `a1`, via `offsetCameraLocalX` de `ps2_pc_controls.h`; o jogo continua transformando, colidindo e olhando para a linha de mira. `Right` = `+offset`, `Left` = `-offset`, `Center` = original. A troca desliza com `ShoulderGlide` (mola criticamente amortecida, avançada pelo tempo de quadro do jogo em `f12`), `PS2X_CAMERA_GLIDE` segundos (padrão `0.35`, `0` = instantâneo, máximo `2`). Modo trocado por `H`/`F6` (`Pad.cpp`) ou inicial por `PS2X_CAMERA_SHOULDER=right|left|center`; `PS2X_CAMERA_OFFSET` (padrão `8`, de `2` a `65`); `PS2X_TRACE_CAMERA=1` imprime os vetores nativos. Escrever nos presets `cam_back`/`cam_side` da RDRAM não funciona: o tick de gameplay não os usa para posicionar.
- `../../include/runtime/ps2_vblank_pacing.h`: hora do host do próximo vblank, usada por `Kernel/EeScheduler.cpp`. A agenda é fixa (anterior + 16,667 ms), mas a dívida acima de 2 períodos é perdoada: o SOCOM avança 33 ms por quadro, e repor vblanks atrasados fazia o jogo acelerar depois de um trecho pesado. Teste: suíte `ps2_vblank_pacing`.
- `PS2X_TRACE_MOUSE=1` imprime os nós abertos (`[mouse] evdev abriu ...`), a troca de foco, cada amostra com movimento e o stick escrito em cada socket (`[mouse:pad]`). `PS2X_PAD_IGNORE_FOCUS=1` aceita entrada sem foco, para a janela oculta do `PS2X_HEADLESS=1`.

## Microfone (`PS2X_VOICE_MODE`, `PS2X_MIC_GAIN`)

- `ps2_mic.{h,cpp}` (`Ps2MicRingBuffer` + `Ps2MicDevice`): implementa `HeadsetAudioDevice` usando `miniaudio` (já embutido na Raylib 5.5) em modo `ma_device_type_capture` (`s16`), com ring buffer de ~0,5 s e ganho `PS2X_MIC_GAIN` (padrão `1.0`). Em `PS2X_HEADLESS=1` mantém modo silencioso sintético sem abrir dispositivo.
- `PS2X_VOICE_MODE=psvr`: ativa `PS2IopHostAdapter::headsetAudioDevice()` e desliga `[psvr:skip]` em `ps2_runtime.cpp`. Teste: suíte `ps2_mic` (`ps2xTest/src/ps2_mic_tests.cpp`).
- **Estado do reconhecimento (2026-12-08):** a missão carrega com
  `PS2X_VOICE_MODE=psvr`. Antes ela travava (`Sampling frequency %d.`) porque
  `PMFHL.LW` ignorava `HI1/LO1`: `__muldi3` errado fazia o `atoi` do jogo
  devolver 0 para `"8000"` (`../../include/runtime/ps2_pmfhl.h`). Ainda não
  verificado se as ordens são reconhecidas.
- **Travava ao apertar o botão de falar:** o `lgaud` anunciava buffer de
  `0x800` bytes, o jogo lê 9000 e a `lgAudRead` dele repetia para sempre o
  pedido recusado. O driver original usa 65536
  (`../../../ps2xIOP/src/modules/lgaud.cpp`).
- `../../include/runtime/ps2_mic_meter.h` (`Ps2MicMeter`): com
  `PS2X_TRACE_MIC=1` o `ps2_mic.cpp` diz qual dispositivo abriu e, a cada
  segundo gravando, quantas amostras chegaram, o pico e quanto o jogo leu.
  Falha ao abrir o microfone sai no log mesmo sem a chave.
- `../../include/runtime/ps2_mic_file.h` (`Ps2MicFileSource`):
  `PS2X_MIC_FILE=<arquivo>` troca o microfone por um áudio cru s16le mono, na
  taxa que o jogo abre (8000 Hz), em tempo real e em laço. Serve para repetir
  uma ordem de voz sem janela. Criado em `ps2_iop_host.cpp`.
- `../../include/runtime/ps2_talk_indicator.h`: aviso "MIC: FALE" com barra de
  volume na janela enquanto o botão de falar (○, Tab) está apertado.
  `Kernel/Stubs/Pad.cpp` escreve o botão, `ps2_mic.cpp` o estado e o volume,
  `ps2_runtime.cpp` desenha.

## Sondas do despacho de saltos

`../../include/runtime/ps2_dispatch_probes.h`: `dispatchGuestBranch`
(`ps2_runtime.cpp`) só chama `probeGuestBranch`, onde ficam os rastreadores,
quando uma das chaves dessa lista está ligada. Sonda nova entra na lista.

## Alvo de quadros (`PS2X_TARGET_FPS=30..60`)

- `../../include/runtime/ps2_target_fps.h` troca a palavra `0x006A1078` da RAM do jogo, só enquanto ela vale o padrão 30; `ps2_runtime.cpp` chama no laço do host quando o override do SOCOM está ativo. Teste: suíte `PS2TargetFps`.

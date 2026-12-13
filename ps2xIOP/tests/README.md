# ps2xIOP/tests — Testes do Subsistema IOP

Suítes unitárias para o emulador de IOP, carregamento de módulos IRX, resolução de imports e sincronização do kernel.

## Arquivos
- `iop_compat_test_support.h` — host sintético e construtor de IRX mínimo em memória.
- `iop_compatibility_tests.cpp` — compatibilidade dos serviços HLE e ciclo de vida de módulos.
- `iop_emulator_tests.cpp` — núcleo R3000A, escalonador de threads, timers, DMA e eventos.
- `iop_import_tests.cpp` / `iop_import_version_tests.cpp` — resolução de tabelas de imports/exports e versões.
- `iop_nested_wait_tests.cpp` — `WaitSema` em chamadas aninhadas (handlers de RPC fora de thread corrente): verifica espera pelo sinal de outra thread e retorno `KE_SEMA_ZERO` (`-419`) quando ninguém sinaliza.
- `iop_module_args_tests.cpp` — o `_start` de um IRX recebe `argc`/`argv` (`argv[0]` é o caminho, depois cada string do bloco de argumentos), montados por `../src/emulator/services/iop_module_argv.h`. O 989snd lê `stream_priority=18` assim.
- `iop_unaligned_load_tests.cpp` — o par `lwl`/`lwr` em sequência lê a palavra desalinhada inteira nas duas ordens (`../src/emulator/core/iop_cpu.cpp`).
- `iop_heap_tests.cpp` — o heap do IOP (`../src/emulator/core/iop_memory.cpp`) reaproveita bloco liberado, aguenta ciclos de carregar e soltar banco e informa maior buraco e total livre.
- `iop_thread_trace_tests.cpp` — `IopKernel::describeThreads()` lista estado, prioridade, pc e fatias de cada thread (`PS2X_IOP_TRACE_THREADS`).
- `iop_snd_batch_tests.cpp` — decodifica o lote de comandos do 989snd (RPC `0x123456` fn 77) e filtra o que vira linha de log (`../src/emulator/services/iop_snd_batch.h`).
- `iop_pc_probe_tests.cpp` — a sonda `PS2X_IOP_PROBE_PC` (`../src/emulator/core/iop_pc_probe.h`): lista em hex, limite de registros por endereço, erro que cita o endereço inválido e o formato da linha.
- `iop_cdvd_trace_tests.cpp` — a linha de `PS2X_TRACE_IOP_CDVD` (`../src/emulator/imports/iop_cdvd_trace.h`): nome da chamada, argumentos, retorno, ordinal não tratado e junção de linhas repetidas.
- `iop_sif_other_data_tests.cpp` — `sceSifGetOtherData` (sifcmd 23, em `../src/emulator/services/iop_rpc.cpp`) copia bytes da RAM do EE para a do IOP e preenche `rd`; origem ilegível devolve erro em vez de dado falso. O 989snd busca assim o cabeçalho e os dados de cada stream VAG.
- `iop_lgaud_tests.cpp` — RPCs do `lgaud` (`0x50494C42`): `Init` sem headset, `Enumerate`, `Open`, `StartRecording`, `Read` exato sem completar com silêncio, e leitura do bloco de 9000 bytes que o SOCOM CA pede.

## Como compilar e executar
```bash
cmake -S . -B build/iop_tests -G Ninja -DPS2X_IOP_BUILD_TESTS=ON
cmake --build build/iop_tests --target ps2_iop_nested_wait_tests ps2_iop_lgaud_tests \
    ps2_iop_module_args_tests ps2_iop_unaligned_load_tests ps2_iop_heap_tests \
    ps2_iop_thread_trace_tests ps2_iop_snd_batch_tests ps2_iop_pc_probe_tests \
    ps2_iop_cdvd_trace_tests ps2_iop_sif_other_data_tests
./build/iop_tests/ps2xIOP/ps2_iop_nested_wait_tests
./build/iop_tests/ps2xIOP/ps2_iop_lgaud_tests
./build/iop_tests/ps2xIOP/ps2_iop_module_args_tests
./build/iop_tests/ps2xIOP/ps2_iop_unaligned_load_tests
./build/iop_tests/ps2xIOP/ps2_iop_heap_tests
./build/iop_tests/ps2xIOP/ps2_iop_thread_trace_tests
./build/iop_tests/ps2xIOP/ps2_iop_snd_batch_tests
./build/iop_tests/ps2xIOP/ps2_iop_pc_probe_tests
./build/iop_tests/ps2xIOP/ps2_iop_cdvd_trace_tests
./build/iop_tests/ps2xIOP/ps2_iop_sif_other_data_tests
```

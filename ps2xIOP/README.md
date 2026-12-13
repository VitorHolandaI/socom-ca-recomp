# ps2xIOP

`ps2xIOP` runs original IRX modules on an R3000A interpreter, with a virtual
IOP kernel providing imports without a PS2 BIOS. The C++20 static library
`ps2_iop` / `ps2x::iop` is linked into `ps2xRuntime`.

## Execution policy

Game-specific IOP code executes from IRX modules. There is no game-profile
selection or native profile-plugin loader. A physical IRX RPC server is
authoritative for its SID.

Generic HLE services remain available when no loaded IRX provides an endpoint:

| Service | SID | Activation |
| --- | --- | --- |
| MCSERV | `0x80000400`, `0x80000480` | Recognized module load |
| LIBSD | `0x80000701` | Recognized module load |
| DBCMAN | `0x80001300` | Recognized module load |

These services are dormant before module load and after reset or the final
module stop. Unknown modules fail to load; unknown RPC SIDs remain unhandled.
Games previously using TSNDDRV, CRI DTX, CLFILE, SOUND or SDRDRV profiles now
require their IRX modules and support for the imports and hardware they use.

## Lifecycle and transport

- `reset()` clears loaded modules, HLE service state and emulator state.
- `loadModule(...)` / `loadModuleBuffer(...)` load and start an IRX.
  The start entry gets `argc`/`argv` as modload builds them (`argv[0]` is the
  path, then each NUL-terminated argument; `src/emulator/services/iop_module_argv.h`).
- `stopModule(...)` releases a module and its owned state.
- `runEeCycles(...)` advances the IOP from EE cycle accounting.
- `selectRpcAbi(...)`, `handleRpc(...)` and `onSifTransfer(...)` connect SIF transport.

IOP RAM is separate from EE RAM. The transport copies data through the IOP
memory accessors; SIF notifications do not mirror bytes into equal-numbered EE
addresses. `RpcResult` describes completion and dispatch actions for the runtime.

Link with `target_link_libraries(my_runtime PRIVATE ps2x::iop)`. The public API
is [iop_subsystem.h](include/ps2x/iop/iop_subsystem.h); `PS2Runtime` owns its
subsystem and host adapter.

## Sound (SPU2)

The SPU2 is emulated in [src/emulator/core](src/emulator/core/README.md):
registers at `0x1F900000`, DMA channels 4 and 7, AutoDMA and 2 x 24 ADPCM
voices, clocked from the IOP cycle count. The original sound driver IRX
(989snd for SOCOM CA) runs unmodified on top of it.

The host hears it by returning an `AudioFrameSink` from
`IopHost::audioFrameSink()`: 48 kHz, 16-bit stereo frames in emulated time.
Returning `nullptr` (the default) keeps registers, `ENDX` and interrupts
moving without decoding or mixing. `PS2X_SPU2_TRACE=1` logs key-ons, DMA bytes
and AutoDMA chunks once per emulated second; `PS2X_TRACE_SND_RPC=1` logs every
call to SID `0x123456`. fn 77 is a command batch, not polling: its commands are
decoded as `[sndrpc:lote] <id>(<argument words>)`, each id only the first 8
times it is seen, with totals (`sub<id>=<n>`) every 500 calls.
`PS2X_IOP_TRACE_THREADS=<seconds>` prints the IOP thread table periodically.
`PS2X_TRACE_IOP_CDVD=1` logs every cdvdman call a module makes (`[iop-cdvd]`),
and `PS2X_IOP_PROBE_PC=<hex,...>` logs the registers when the IOP reaches an
address (`[iop-probe]`).

The IOP heap reuses freed blocks (first fit). 989snd swaps sound banks per
mission and depends on it. VAG streams (music, voices) are fed from EE RAM:
989snd pulls them with `sceSifGetOtherData` (sifcmd 23).

## USB Headset (`lgaud`, SID `0x50494C42`)

`lgAudInit` reports a 65536-byte stream buffer, the value the original
`LGAUD.IRX` prints. Games size their reads from it: SOCOM CA reads 9000 bytes
at a time and its library retries forever if the limit is smaller.

`src/modules/lgaud.cpp` implements `lgAudInit`, `Enumerate`, `Open`, `Close`,
`StartRecording`/`StopRecording`, `Read`, `Write`/`WriteVag`, `GetAvailableRecordingBytes`,
`GetRemainingPlaybackBytes`, and volume RPCs against `IopHost::headsetAudioDevice()`
(`HeadsetAudioDevice` in `include/ps2x/iop/iop_host.h`). When `nullptr`, only
`lgAudInit` succeeds and other calls return `0x80000001` (no device).

## Diagnostics and tests

`debugSnapshot()` exposes emulator cycle/instruction counts, loaded module,
thread and RPC-server counts, generic service metrics and load diagnostics.
The runtime debugger renders these in the **IOP/SIF** tab.

Build standalone tests with:

```sh
cmake -S ps2xIOP -B out/build/iop-tests -DPS2X_IOP_BUILD_TESTS=ON
cmake --build out/build/iop-tests
ctest --test-dir out/build/iop-tests --output-on-failure
```

Guest `printf` and `fdprintf` are formatted by
`src/emulator/imports/iop_printf_format.h` (flags, width, `d i u x X c s p`),
so module logs show their real arguments.

The suites cover IRX execution, RPC, imports, version resolution and generic
HLE compatibility. `ps2x_tests` also covers runtime SIF RPC/DMA integration.

## Lotes de ciclos do IOP

`IopSubsystem::runEeCycles` acumula os ciclos da EE (`iop_cycle_batch.h`) e só
roda o IOP a cada 4096, cerca de 14 us de PS2; RPC, SIF, carga de módulo e
acesso à memória rodam o que está pendente antes. Baixa a thread principal de
84% para 63%. Custo conhecido: o jogo deixa de ser determinístico entre rodadas,
sem causa achada. `PS2X_IOP_BATCH_CYCLES=0` desliga (use com o oráculo do VU1 e
para descartar o lote ao investigar um defeito).

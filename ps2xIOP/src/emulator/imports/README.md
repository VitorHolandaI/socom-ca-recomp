# ps2xIOP/src/emulator/imports

As bibliotecas do kernel do IOP que os módulos IRX importam, implementadas em
C++ no lugar da BIOS. Quando a CPU chega num stub de import, `step` em
`../iop_emulator.cpp` pede a `iop_imports` que identifique biblioteca e
ordinal e chama o `dispatchImport` correspondente daqui (ou do kernel em
`../core/iop_kernel.cpp`, ou do `IopRpcBridge` em `../services/iop_rpc.cpp`).
Todas leem os argumentos de `IopCpuState` (`a0..a3`) e devolvem em `v0`.

## Arquivos

- `iop_imports.{h,cpp}`: `IopImportRegistry`. Acha as tabelas de import e
  export na imagem carregada, liga import de um módulo ao export de outro e
  decodifica um PC em (biblioteca, versão, ordinal).
- `iop_loadcore.{h,cpp}`: `loadcore`: registro de bibliotecas exportadas e
  `QueryLibraryEntryTable`, em cima do `IopImportRegistry`.
- `iop_sysmem.{h,cpp}`: `sysmem`: `AllocSysMemory`, `FreeSysMemory` e as
  consultas de memória livre, em cima do heap de `../core/iop_memory.cpp`.
  O 989snd aloca aqui cada banco de som.
- `iop_heaplib.{h,cpp}`: `heaplib`, o mesmo heap por outra interface.
- `iop_cdvd.{h,cpp}`: `cdvdman`: leitura de setores da imagem do disco pelo
  `IopHost`, callback de fim de leitura, `sceCdSearchFile`. Usado pelo
  989snd (bancos e streams) e pelo `CDVDSTM.IRX`.
- `iop_cdvd_trace.h`: a linha de `PS2X_TRACE_IOP_CDVD` e o agrupador de
  linhas repetidas. Usado só por `iop_cdvd.cpp`.
- `iop_ioman.{h,cpp}`: `ioman`, só o registro de drivers de dispositivo
  (`AddDrv`/`DelDrv`); chama o `init`/`deinit` do driver pelo
  `IopGuestExecutor`.
- `iop_intrman.{h,cpp}`: `intrman`: registrar e soltar handler de
  interrupção, habilitar e desabilitar por linha e na CPU.
- `iop_timrman.{h,cpp}`: `timrman`, os timers de hardware (alocar, modo,
  contador, comparador).
- `iop_vblank.{h,cpp}`: `vblank`: esperar o vblank e registrar handler.
- `iop_stdio.{h,cpp}`, `iop_printf_format.h`: `printf` do módulo, que sai no
  log como `[IOP printf]`.
- `iop_sysclib.{h,cpp}`: `sysclib`: funções de memória e string da libc do
  IOP e um `sprintf` parcial.

## Como usar

- Import que falta aparece no log como
  `[IOP] unhandled import <lib>:<ordinal> version=.. pc=..`. Acrescente o
  `case` no `dispatchImport` da biblioteca.
- `PS2X_TRACE_IOP_CDVD=1`: uma linha `[iop-cdvd] <nome>(a0, a1, a2) -> v0
  ra=..` por chamada ao `cdvdman`; chamadas iguais em sequência viram
  `(repetiu Nx)`.
- Testes em `../../../tests` (`iop_import_tests.cpp`,
  `iop_import_version_tests.cpp`, `iop_cdvd_trace_tests.cpp`,
  `iop_heap_tests.cpp`).

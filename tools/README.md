# tools

Ferramentas de build fora do CMake, usadas para deixar o recomp mais rápido.
Nada aqui entra no binário do jogo, exceto o `.inc` que o gerador escreve.

- `vu1_aot/`: traduz o microcódigo do VU1 para C++ (`PS2X_VU1_AOT_INC`).
- `pgo/`: monta o runner com PGO por cima desse `.inc` e abre o jogo.
- `medicao/`: mede FPS e velocidade do jogo e roda suítes escolhidas.
- `socom_recipe/`: monta o ELF mesclado (executável do disco mais o engine S3CORE) a partir do disco e de um savestate do usuário.

Fluxo: o runtime grava o blob e o inventário (`PS2X_VU1_DUMP_PROGS=1`),
`vu1_aot` gera o `.inc`, `pgo` compila, treina e recompila.

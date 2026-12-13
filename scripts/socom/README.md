# scripts/socom

Dados de configuração da recompilação do SOCOM CA, lidos por `../build_socom.sh`.
São só endereços e nomes de função (saída da análise no Ghidra), sem código do jogo.

- `socom-ca.toml.in`: config do `ps2_recomp` com 746 entry points e a lista de
  stubs. Os três caminhos (`@SOCOM_ELF@`, `@SOCOM_OUT@`, `@SOCOM_CSV@`) são
  trocados por `sed` no `build_socom.sh`, que grava o resultado em
  `build/socom/socom-ca.toml`.
- `functions-compact.csv`: 19.672 funções (nome, início, fim) sem sobreposição,
  referenciada por `ghidra_output` no TOML.

Para mudar a lista de funções, edite o CSV; para mudar stubs ou entry points,
o `.toml.in`. Quem escreve: nós (versionado). Quem lê: `ps2_recomp`.

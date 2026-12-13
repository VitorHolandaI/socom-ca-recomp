# socom_recipe

Monta, a partir do disco de quem clona, o ELF que o `ps2_recomp` lê. O engine
do jogo (S3CORE) só existe montado na RAM em execução; o recompilador precisa
ver esse código, então ele é colado ao executável do disco. Nada aqui
traz dados do jogo: o usuário fornece o disco e o savestate.

- `extract_s3core.py`: recorta a imagem do engine (`0x5b1e00` bytes em `0x1f6f00`)
  de um savestate do PCSX2 (`eeMemory.bin` dentro do `.p2s`). Exige Python 3.14+
  (zip com zstd) e recusa estado sem o cabeçalho `MWo3`, isto é, tirado antes do
  loader terminar. Alimenta o `make_merged_elf.py`.
- `make_merged_elf.py`: pega `SCUS_975.45` e a imagem, anexa em `0x196000` e
  ajusta o `PT_LOAD` e a seção de `0x1f6f00`. Conferido contra o ELF usado nos
  testes do projeto: a saída é idêntica byte a byte. O `ps2_recomp` lê o resultado.
- `extract_vu_programs.py`: remonta os microprogramas do VU1 e do VU0 a partir
  dos pacotes VIF `MPG` do ELF montado, sem ninguém jogar. Aceita um envio, ou
  um por cima de outro, quando a impressão digital bate. `scripts/build_socom.sh`
  e `optimize_socom.sh` chamam via `tools/pgo/aot_sources.sh`.
- `pcsx2_capture.py`: sobe o disco no PCSX2 da pessoa, espera o `MWo3` pelo
  PINE, mais 2 s, e salva o estado (10 a 13 bytes diferentes em 5 capturas; a
  0,5 s são 716 mil). Liga o `EnablePINE` só durante a captura e usa um slot
  livre. `pine_client.py` fala o protocolo. Testado com o AppImage 2.8.2; o
  flatpak não foi testado.
- `vu_programs.json`: nome, impressão digital, tamanho e pontos de entrada de
  cada microprograma. São só números; nenhum código do jogo.
- `test_*.py`: testes com ELF e zip sintéticos (`python3 -m unittest -q` aqui).

## Como usar
```sh
python3 extract_s3core.py "SCUS-97545 (D7CFDCCF).01.p2s" s3core.bin
python3 make_merged_elf.py SCUS_975.45 s3core.bin socom_ca_merged.elf
```
O savestate vem do PCSX2 com a sua BIOS e o seu disco, tirado **no primeiro logo**,
depois que o loader terminou e antes do engine inicializar. Antes disso o
`extract_s3core.py` recusa o estado (sem `MWo3`). Depois do memory card ele aceita
mas o jogo trava ao subir do zero. Medido contra o dump de referência: estado do
logo = 13 bytes diferentes (7 no código, duas instruções em `0x281968`) e boota;
estado depois do memory card = ~22 mil bytes diferentes e trava. Se o jogo travar
com `missing-target`, tire outro estado mais cedo.

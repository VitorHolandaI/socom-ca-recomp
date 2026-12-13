# Incluído por play_socom_hd.sh e socom_launcher.sh: qual binário o jogador abre.

# uso: runner_do_jogo <raiz do repo> ; imprime o caminho. RUNNER_BIN troca.
runner_do_jogo() {
    local raiz=$1 runner mais_novo
    runner="${RUNNER_BIN:-$raiz/build/pgo_atual/ps2EntryRunner_use}"
    if [ ! -x "$runner" ]; then
        echo "runner inexistente: '$runner'; rode tools/medicao/montar_jogo.sh" >&2
        return 1
    fi
    # Código mais novo que o binário: o jogador testaria uma versão velha.
    mais_novo=$(find "$raiz/ps2xRuntime/src/lib" "$raiz/ps2xRuntime/include" \
        "$raiz/ps2xIOP" -type f \( -name '*.cpp' -o -name '*.h' \) \
        -newer "$runner" -print -quit)
    if [ -n "$mais_novo" ]; then
        echo "aviso: '$mais_novo' é mais novo que o runner; rode" \
            "tools/medicao/montar_jogo.sh" >&2
    fi
    printf '%s\n' "$runner"
}

# O runtime só testa se a variável existe: desligar com 0 exige removê-la.
escolher_vertices_nativos() {
    if [ "${PS2X_VU1_NATIVE:-1}" = 0 ]; then
        unset PS2X_VU1_NATIVE
    else
        export PS2X_VU1_NATIVE=1
    fi
}

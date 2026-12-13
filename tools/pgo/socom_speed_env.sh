# Chaves PS2X_* que o SOCOM CA usa para chegar a 30 FPS. Carregado com source
# por socom_env.sh (treino e play.sh) e por scripts/play_socom.sh.
SOCOM_SPEED_ENV=(
    PS2X_GS_BACKEND=gl PS2X_GS_TEX_SOURCE_HASH=1
    PS2X_VU1_AOT=1 PS2X_VU1_FAST=1 PS2X_VU1_FLAG_SHORTCUT=1
    PS2X_VU1_LEAN_RESET=1 PS2X_VU1_DOUBLE_FLAGS=1
    PS2X_VU1_SIMD_FLAGS=1 PS2X_VU1_LAZY_FLAGS=1 PS2X_VU1_SKIP_UNREAD_FLAGS=1
    PS2X_VU_GS_THREAD=1 PS2X_GS_THREAD=1 PS2X_VU_GS_QUEUE=4096 PS2X_PIN_PCORES=1 PS2X_VU0_AOT=1 PS2X_VU0_DIRECT=1
    PS2X_FIX_PVR_FREQ=1
    # Contador de voltas do loop do jogo: o overlay mostra o FPS real.
    PS2X_GUEST_FRAME_COUNTER="${PS2X_GUEST_FRAME_COUNTER:-0x78CBD0}"
)

# Receita do runner do jogador: usada por medicao/montar_jogo.sh e por
# scripts/optimize_socom.sh, para os dois nao divergirem.
SOCOM_GENERATE_FLAGS="--fmac-lanes --clip-pass-hook --pending-p-blocks --lift-mac-reads --native-vertex-hook"
SOCOM_VU0_GENERATE_FLAGS="--fmac-lanes --direct"
SOCOM_TRAIN_ENV="PS2X_VU1_GPU_CLIP=1 PS2X_VU1_NATIVE=1"

# Answers and options kept between runs; the environment wins over the file.
CONFIG="${XDG_CONFIG_HOME:-$HOME/.config}/socom-ca/config.env"
SAVED_KEYS=(SOCOM_ISO SOCOM_SAVESTATE SOCOM_PCSX2 SOCOM_PCSX2_DIR SOCOM_FPS SOCOM_SIGHT SOCOM_SIGHT_MOD
    SOCOM_GPU SOCOM_VOICE SOCOM_PC SOCOM_HD SOCOM_OPTIMIZE SOCOM_REALESRGAN)
export SOCOM_WORK="${SOCOM_WORK:-${XDG_DATA_HOME:-$HOME/.local/share}/socom-ca}"

load_config() {
    [ -f "$CONFIG" ] || return 0
    local key value
    # Read as data, never sourced: a path with spaces or $ stays a path.
    while IFS='=' read -r key value; do
        case " ${SAVED_KEYS[*]} " in *" $key "*) ;; *) continue ;; esac
        [ -n "${!key:-}" ] || export "$key=$value"
    done < "$CONFIG"
}

save_config() {
    local key
    mkdir -p "$(dirname "$CONFIG")"
    for key in "${SAVED_KEYS[@]}"; do
        [ -z "${!key:-}" ] || printf '%s=%s\n' "$key" "${!key}"
    done > "$CONFIG"
}

ask() { # variable, question
    local answer
    [ -z "${!1:-}" ] || return 0
    [ -t 0 ] || die "$1 is not set and there is no terminal to ask"
    read -rp "$2: " answer
    # A typed ~ is not expanded by the shell.
    answer="${answer/#\~/$HOME}"
    [ -n "$answer" ] || die "$1 was left empty"
    export "$1=$answer"
}

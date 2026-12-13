# Checks only: nothing is ever installed. Everything missing is listed at once.
MIN_FREE_GB=8 # extracted disc (3.8) + build (1.4) + generated (0.5) + slack

older_than() { # found, required
    [ "$1" != "$2" ] && [ "$(printf '%s\n%s\n' "$1" "$2" | sort -V | head -n1)" = "$1" ]
}

require() { # command, minimum version or empty
    local found
    if ! command -v "$1" >/dev/null; then
        MISSING+=("$1: not found${2:+ (needs $2 or newer)}")
        return 0
    fi
    [ -n "$2" ] || return 0
    found="$("$1" --version | grep -oE '[0-9]+\.[0-9]+(\.[0-9]+)?' | head -n1)"
    ! older_than "$found" "$2" || MISSING+=("$1 $found: needs $2 or newer")
}

check_requirements() {
    local free
    MISSING=()
    require git ""
    require cmake 3.21
    require c++ ""
    require make ""
    require python3 3.14
    require bsdtar ""
    [ "${SOCOM_OPTIMIZE:-0}" != "1" ] || require ninja ""
    mkdir -p "$SOCOM_WORK"
    free="$(df --output=avail -BG "$SOCOM_WORK" | tail -n1 | tr -dc '0-9')"
    [ -d "$SOCOM_WORK/disc" ] || [ "$free" -ge "$MIN_FREE_GB" ] ||
        MISSING+=("disk: ${free} GB free in $SOCOM_WORK, needs ${MIN_FREE_GB} GB")
    [ "${#MISSING[@]}" -eq 0 ] || die "missing requirements:$(printf '\n  - %s' "${MISSING[@]}")"
}

check_iso() {
    [ -f "$SOCOM_ISO" ] || die "SOCOM_ISO='$SOCOM_ISO' is not a file; expected your SOCOM CA disc image"
    bsdtar -tf "$SOCOM_ISO" SCUS_975.45 >/dev/null 2>&1 ||
        die "'$SOCOM_ISO' has no SCUS_975.45; expected the NTSC-U disc SCUS-97545"
}

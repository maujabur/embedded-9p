# shellcheck shell=bash
# Shared helpers for build.sh, freeze.sh and flash.sh. Sourced, not executed.
# Rule for everything here: a credential value is compared, never printed.

die() { printf 'error: %s\n' "$*" >&2; exit 1; }

# Value of KEY in a Kconfig-style file (sdkconfig, sdkconfig.local):
# prints the text between the quotes, nothing if the key is absent.
# Exit 3 if the key appears more than once or the line is not CONFIG_X="..." with
# no backslash and no inner double quote (kept simple so that "equal" really
# means equal).
kconfig_get() { # file key
    local file=$1 key=$2 n line
    [ -f "$file" ] || return 0
    n=$(grep -c "^$key=" "$file" || true)
    [ "$n" -le 1 ] || return 3
    [ "$n" -eq 1 ] || return 0
    line=$(grep "^$key=" "$file")
    case "$line" in
        "$key=\"\"") printf ''; return 0 ;;
    esac
    [[ "$line" =~ ^$key=\"([^\"\\]*)\"$ ]] || return 3
    printf '%s' "${BASH_REMATCH[1]}"
}

# Same for the generated config/sdkconfig.h: #define KEY "value"
cheader_get() { # file key
    local file=$1 key=$2 line
    [ -f "$file" ] || return 0
    line=$(grep "^#define $key " "$file" || true)
    [ -n "$line" ] || return 0
    [[ "$line" =~ ^#define\ $key\ \"([^\"\\]*)\"$ ]] || return 3
    printf '%s' "${BASH_REMATCH[1]}"
}

sha256_of() { sha256sum -- "$1" | cut -d' ' -f1; }

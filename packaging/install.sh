#!/bin/sh
set -eu

replace=ask
while [ "$#" -gt 0 ]; do
    case "$1" in
        --replace) replace=yes ;;
        --no-replace) replace=no ;;
        -h|--help)
            echo "Usage: $0 [--replace | --no-replace]"
            echo 'Installs to VST3_PATH_USER, CLAP_PATH_USER, and LV2_PATH_USER when set, or ~/.vst3, ~/.clap, and ~/.lv2.'
            exit 0 ;;
        *) printf 'Unknown option: %s\n' "$1" >&2; exit 2 ;;
    esac
    shift
done

payload=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
product='@PRODUCT_NAME@'
prefix='@PACKAGE_PREFIX@'
: "${HOME:?Set HOME to the intended user directory}"

install_format() (
    format=$1
    bundle=$2
    destination=$3
    case "$destination" in /*) ;; *) echo "Use an absolute directory: $destination" >&2; exit 2 ;; esac
    source=$payload/$format/$bundle
    target=$destination/$bundle
    [ -e "$source" ] || { echo "Missing payload: $source" >&2; exit 1; }
    mkdir -p -- "$destination"
    lock=$destination/.$bundle.install
    mkdir -- "$lock" || { echo "Installation lock exists: $lock" >&2; exit 1; }
    cleanup() {
        if [ -e "$lock/previous" ] || [ -L "$lock/previous" ]; then
            if ! [ -e "$target" ] && ! [ -L "$target" ]; then
                mv -T -- "$lock/previous" "$target" || :
            fi
        fi
        if [ -e "$lock/new" ] || [ -L "$lock/new" ]; then
            rm -rf -- "$lock/new"
        fi
        rmdir -- "$lock" 2>/dev/null || printf 'Recovery files retained in %s\n' "$lock" >&2
    }
    trap cleanup EXIT
    trap 'exit 1' HUP INT TERM
    if [ -e "$target" ] || [ -L "$target" ]; then
        case "$replace" in
            no) echo "Already installed: $target" >&2; exit 1 ;;
            ask)
                [ -t 0 ] || { echo "Use --replace to replace $target" >&2; exit 1; }
                printf 'Replace %s? [y/N] ' "$target"
                read -r answer
                case "$answer" in y|Y|yes|YES) ;; *) exit 1 ;; esac ;;
        esac
    fi
    cp -a -- "$source" "$lock/new"
    if [ -e "$target" ] || [ -L "$target" ]; then
        mv -T -- "$target" "$lock/previous"
    fi
    mv -T -- "$lock/new" "$target"
    if [ -e "$lock/previous" ] || [ -L "$lock/previous" ]; then
        rm -rf -- "$lock/previous"
    fi
    printf 'Installed %s\n' "$target"
)

for document in LICENSE THIRD_PARTY_NOTICES.txt; do
    [ -s "$payload/$document" ] || { echo "Missing $document" >&2; exit 1; }
done

install_format VST3 "$product.vst3" "${VST3_PATH_USER:-$HOME/.vst3}"
install_format CLAP "$product.clap" "${CLAP_PATH_USER:-$HOME/.clap}"
install_format LV2 "$product.lv2" "${LV2_PATH_USER:-$HOME/.lv2}"

documents=$HOME/.local/share/NeonSun/$prefix
mkdir -p -- "$documents"
install -m 644 -- "$payload/LICENSE" "$payload/THIRD_PARTY_NOTICES.txt" "$documents"

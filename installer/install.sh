#!/bin/sh
set -eu

usage() {
    printf 'Usage: sh install.sh [PREFIX]\n'
    printf 'Installs the bundled nour binary into PREFIX/bin (default: ~/.local/bin).\n'
}

case ${1-} in
    -h|--help) usage; exit 0 ;;
esac
if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ -z "$1" ]; }; then
    usage >&2
    exit 2
fi

prefix=${1:-"$HOME/.local"}
case $prefix in
    /*) ;;
    *) prefix=$PWD/$prefix ;;
esac
package_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
binary=$package_dir/nour

if [ ! -x "$binary" ]; then
    printf 'Bundled nour binary is missing. Run this script from an extracted Nour release archive.\n' >&2
    exit 1
fi
if ! version=$("$binary" --version); then
    printf 'The bundled nour binary could not run. Check your OS and architecture.\n' >&2
    exit 1
fi

bin_dir=$prefix/bin
mkdir -p "$bin_dir"
if [ -d "$bin_dir/nour" ]; then
    printf 'Cannot install over a directory: %s\n' "$bin_dir/nour" >&2
    exit 1
fi
stage=$(mktemp -d "$bin_dir/.nour-install.XXXXXX")
trap 'rm -rf "$stage"' EXIT
trap 'exit 1' HUP INT TERM
install -m 755 "$binary" "$stage/nour"
mv -f "$stage/nour" "$bin_dir/nour"
printf 'Installed %s at %s\n' "$version" "$bin_dir/nour"
case :${PATH-}: in
    *:"$bin_dir":*) ;;
    *) printf 'Add %s to your PATH to run nour by name.\n' "$bin_dir" ;;
esac

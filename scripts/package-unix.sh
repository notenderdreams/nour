#!/bin/sh
set -eu

if [ "$#" -ne 2 ]; then
    printf 'Usage: sh scripts/package-unix.sh VERSION OUTPUT_DIRECTORY\n' >&2
    exit 2
fi

version=$1
output_dir=$2
case $output_dir in
    /*) ;;
    *) output_dir=$PWD/$output_dir ;;
esac

case "$(uname -s):$(uname -m)" in
    Darwin:arm64) platform=macos-arm64 ;;
    Linux:aarch64|Linux:arm64) platform=linux-arm64 ;;
    Linux:x86_64) platform=linux-x86_64 ;;
    *) printf 'Unsupported release host.\n' >&2; exit 1 ;;
esac

cd -- "$(dirname -- "$0")/.."
make EXTRA_CFLAGS=-Werror
actual_version=$(bin/nour --version)
if [ "$actual_version" != "nour v$version" ]; then
    printf 'Expected nour v%s, got %s\n' "$version" "$actual_version" >&2
    exit 1
fi

mkdir -p "$output_dir"
stage=$(mktemp -d "$output_dir/.nour-package.XXXXXX")
trap 'rm -rf "$stage"' EXIT
trap 'exit 1' HUP INT TERM
name=nour-v$version-$platform
mkdir "$stage/$name"
install -m 755 bin/nour installer/install.sh "$stage/$name"
cp LICENSE "$stage/$name/LICENSE"
cp third_party/blake3/LICENSE "$stage/$name/LICENSE-BLAKE3"
tar -czf "$stage/$name.tar.gz" -C "$stage" "$name"
mv -f "$stage/$name.tar.gz" "$output_dir/$name.tar.gz"
printf '%s\n' "$output_dir/$name.tar.gz"

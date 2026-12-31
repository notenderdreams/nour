#!/bin/sh
set -eu

nour_install() {
    case "$(uname -s):$(uname -m)" in
        Darwin:arm64) platform=macos-arm64 ;;
        Linux:aarch64|Linux:arm64) platform=linux-arm64 ;;
        Linux:x86_64) platform=linux-x86_64 ;;
        *) printf 'Nour does not have a release for this OS and architecture.\n' >&2; exit 1 ;;
    esac

    releases=https://github.com/notenderdreams/nour/releases
    latest=$(curl -fsSL --proto '=https' -o /dev/null -w '%{url_effective}' "$releases/latest")
    tag=${latest#"$releases/tag/"}
    if ! printf '%s\n' "$tag" | grep -Eq '^v[0-9]+\.[0-9]+\.[0-9]+$'; then
        printf 'Could not determine the latest Nour release tag.\n' >&2
        exit 1
    fi

    package=nour-$tag-$platform
    temp=$(mktemp -d "${TMPDIR:-/tmp}/nour-download.XXXXXX")
    trap 'rm -rf "$temp"' EXIT
    trap 'exit 1' HUP INT TERM
    curl -fsSL --proto '=https' -o "$temp/$package.tar.gz" "$releases/download/$tag/$package.tar.gz"
    tar -xzf "$temp/$package.tar.gz" -C "$temp"
    sh "$temp/$package/install.sh" "$@"
}

nour_install "$@"

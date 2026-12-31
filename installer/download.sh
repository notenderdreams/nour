#!/bin/sh
set -eu

nour_add_to_path() {
    user_shell=${SHELL-}
    case :${PATH-}: in
        *:"$HOME/.nour/bin":*) return ;;
    esac

    case ${user_shell##*/} in
        zsh) config=${ZDOTDIR:-"$HOME"}/.zshrc ;;
        bash)
            config=$HOME/.bashrc
            if [ "$(uname -s)" = Darwin ]; then
                config=$HOME/.bash_profile
                for profile in .bash_profile .bash_login .profile; do
                    if [ -f "$HOME/$profile" ]; then
                        config=$HOME/$profile
                        break
                    fi
                done
            fi
            ;;
        fish)
            config=${XDG_CONFIG_HOME:-"$HOME/.config"}/fish/conf.d/nour.fish
            mkdir -p "$(dirname "$config")"
            ;;
        sh|dash|ksh|'') config=$HOME/.profile ;;
        *) printf 'Add %s/.nour/bin to your shell PATH.\n' "$HOME"; return ;;
    esac

    case ${user_shell##*/} in
        fish) path_line='fish_add_path "$HOME/.nour/bin"' ;;
        *) path_line='export PATH="$HOME/.nour/bin:$PATH"' ;;
    esac
    if ! grep -Fxqs "$path_line" "$config"; then
        printf '\n%s\n' "$path_line" >> "$config"
    fi
    printf 'Open a new terminal to run nour.\n'
}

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
    if [ "$#" -eq 0 ]; then
        sh "$temp/$package/install.sh" "$HOME/.nour"
        nour_add_to_path
    else
        sh "$temp/$package/install.sh" "$@"
    fi
}

nour_install "$@"

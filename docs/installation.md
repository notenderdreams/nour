# Install Nour

Nour runs on macOS arm64 and Linux x86_64 or arm64.

## Install the latest release

```sh
curl -fsSL https://nour.enderdreams.me/install.sh | sh
export PATH="$HOME/.local/bin:$PATH"
nour --version
```

The installer selects the binary for your platform and puts it in
`~/.local/bin`. Add that directory to your shell's PATH to use Nour in future
terminals. You still need a C compiler to build your projects.

You can also download the archive for your platform from [GitHub Releases](https://github.com/notenderdreams/nour/releases/latest).
Extract it and run `sh install.sh` from the extracted directory.

## Build from source

You need a C11 compiler, `make`, `xxd` and `git`.

| Host | Prerequisites |
| --- | --- |
| macOS | Install the Command Line Tools with `xcode-select --install`. Run `command -v xxd` and install `xxd` if it is missing. |
| Ubuntu | Run `sudo apt-get install build-essential git xxd`. |

```sh
git clone --depth 1 https://github.com/notenderdreams/nour.git
cd nour
make
```

## Run Nour

If you built from source, add the directory containing `bin/nour` to your PATH. From the checkout, run:

```sh
export PATH="$PWD/bin:$PATH"
nour --version
```

This prints the installed Nour version. To use Nour in future terminals, add the same
absolute `bin` path to your shell configuration. You will still need a compiler
to build your own projects.

Next, [build your first project](quick-start.md).

# Install Nour

Build Nour from source on macOS arm64 or Linux x86_64/arm64. You need a C11
compiler, `make`, `xxd` and `git`.

| Host | Prerequisites |
| --- | --- |
| macOS | Install the Command Line Tools with `xcode-select --install`. Run `command -v xxd` and install `xxd` if it is missing. |
| Ubuntu | Run `sudo apt-get install build-essential git xxd`. |

## Build from source

```sh
git clone --depth 1 https://github.com/notenderdreams/nour.git
cd nour
make
```

## Run Nour

Add the directory containing `bin/nour` to your PATH. From the checkout, run:

```sh
export PATH="$PWD/bin:$PATH"
nour --version
```

This prints the installed Nour version. To use Nour in future terminals, add the same
absolute `bin` path to your shell configuration. You will still need a compiler
to build your own projects.

Next, [build your first project](quick-start.md).

# Installation

Build Nour from source with your system C compiler.

You need a C11 compiler, `make`, `xxd` and `git`.

<div class="steps">

### Clone the repository

```sh
git clone https://github.com/notenderdreams/nour.git
cd nour
```

### Bootstrap

`make` builds `bin/nour`.

```sh
make
```

### Put it on your PATH

```sh
export PATH="$PWD/bin:$PATH"
nour --version
```

### Optional: let Nour build itself

```sh
make self
```

</div>

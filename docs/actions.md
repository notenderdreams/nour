# Actions

Use an `Action` for a build step that is not a C compilation: embed data,
generate a header or run a project tool. Attach it to the target that needs
its output so a normal build runs it in the right order.

## Generate a header before compiling

This example embeds a text file in an executable. You need `xxd` on PATH.
From your project directory, create the input:

```sh
mkdir -p assets src
printf 'Hello from an embedded file!\n' > assets/message.txt
```

Save this as `project.nour`:

```nour
Action embed_message = script(
	needs: "assets/message.txt",
	makes: "generated/message.h"
) {
	mkdir -p generated
	xxd -i assets/message.txt > generated/message.h
};

Executable app = {
	.root     = "src/main.c",
	.includes = { "generated" },
	.before   = { &embed_message },
};

Project demo = {
	.targets = { &app },
};
```

Save this as `src/main.c`:

```c
#include <stdio.h>
#include "message.h"

int main(void)
{
	fwrite(assets_message_txt, 1, assets_message_txt_len, stdout);
	return 0;
}
```

Run `nour run`. Nour runs `embed_message` before compiling the app, then the
program prints the embedded message.

## Declare inputs and outputs

`needs` lists the files the action reads; `makes` lists the files it writes.
Nour can reuse the result when the inputs are unchanged and the outputs
still exist.

Try these steps:

1. Run `nour build` again. The action can skip its unchanged work.
2. Change `assets/message.txt`, then run `nour run`. Nour regenerates the
   header and rebuilds the program with the new message.
3. Remove `generated/message.h`, then build. Nour recreates the missing
   output.

Keep generated files out of version control when the build can recreate
them. Declare every input the action reads rather than relying on an
unrelated source edit to trigger it.

## Run an action yourself

```sh
nour actions          # list available actions
nour embed_message   # invoke a named action
```

An action runs from the project root by default. Use `in` to change its
working directory and `env` for environment variables specific to the step.

## Order build steps

- A target's `.before` actions run before it builds.
- A target's `.after` actions run after it links.
- An action's `after` option names other actions that must run first.
- The `only` option restricts an action to named profiles.

For a generated header, attach the action to the Library or Executable
whose sources include it, not just to a later consumer. For cross-builds,
see [Actions in the cross-compilation guide](toolchains.md#actions).

See the [Action reference](manifest.md#action) for syntax and options.

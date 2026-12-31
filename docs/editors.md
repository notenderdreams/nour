# Set up your editor

Nour ships `nour lsp` for `.nour` manifests. It offers diagnostics, completion,
hover, definitions, references and rename. Put `nour` on your editor's PATH.
The server finds the project from the nearest `project.nour`.

## Zed

Follow the Zed setup in [nour-extension](https://github.com/notenderdreams/nour-extension#zed).
It adds highlighting, manifest language features and run buttons.

## Neovim

For highlighting and LSP together, follow the
[Neovim extension setup](https://github.com/notenderdreams/nour-extension#neovim).
For LSP alone on Neovim 0.11 or newer, add this to `init.lua`:

```lua
vim.filetype.add({ extension = { nour = 'nour' } })
vim.lsp.config('nour', {
	cmd = { 'nour', 'lsp' },
	filetypes = { 'nour' },
	root_markers = { 'project.nour' },
})
vim.lsp.enable('nour')
```

Use `:checkhealth vim.lsp` to check whether the client started.

## Other editors

Configure your editor to recognize `*.nour` and start `nour lsp` over standard
input and output. Use `project.nour` as the root marker if your client accepts
one. The server writes logs to standard error.

## C source files

Run `nour build` once so clangd can read `compile_commands.json` for your
project. The database records the settings from the most recent build,
including the selected toolchain. See
[test headers in the editor](testing.md#find-test-headers-in-your-editor)
if your editor cannot find `<nour/test.h>`.

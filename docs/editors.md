# Editor support with `nour lsp`

`nour lsp` is a language server for `.nour` manifests. It ships in the `nour`
binary, so it always matches the version that builds the project. It talks
the Language Server Protocol over stdin and stdout and takes no flags.

## What it offers

- **Diagnostics**: compiler errors in the manifest, at the `.nour` file and
  line the user wrote, refreshed as you type.
- **Completion**: kinds (`Executable`, `Library`, `Module`, ...), their
  fields, and names to reference after `&`, limited to what the field takes.
  Where the editor supports snippets, a kind inserts its declaration and a
  field inserts the shape of its value, with the cursor in each blank.
  Nothing is offered inside a script. `.from = &` offers only Gits, and a
  one-line `Git fmt = github(...);` counts as a declaration for every feature
  below.
- **Hover**: a kind's or field's documentation, and the kind and file of
  what a `&name` refers to.
- **Go to definition**: from `&core` to `Module core = {`, and from an
  `#include` to the file.
- **References** and **rename** of a declared name, across included files.
- **Outline**: the declarations in a file.

The server reads the project from the nearest `project.nour` above the open
file. A file with no `project.nour` above it stands alone.

## Setup

Each editor needs two things: map `*.nour` to a language, and run `nour lsp`
for it. `nour` must be on `PATH`, or give its absolute path.

The Neovim snippet is tested (0.12). In Zed, completion, go to definition and hover were checked by hand.
Helix and VS Code are untested; they follow each editor's documentation as of
December 2026.

### Neovim 0.11+

In `init.lua`:

```lua
vim.filetype.add({ extension = { nour = 'nour' } })

vim.lsp.config('nour', {
	cmd = { 'nour', 'lsp' },
	filetypes = { 'nour' },
	root_markers = { 'project.nour' },
})
vim.lsp.enable('nour')
```

`filetypes` takes filetype names, not extensions, which is why the `nour`
filetype is registered first.

### Helix (untested)

In `~/.config/helix/languages.toml`, or `.helix/languages.toml` in the
project:

```toml
[[language]]
name = "nour"
scope = "source.nour"
file-types = ["nour"]
roots = ["project.nour"]
comment-tokens = "//"
language-servers = ["nour-lsp"]

[language-server.nour-lsp]
command = "nour"
args = ["lsp"]
```

Without a `[[grammar]]` entry there is no highlighting; the server still
runs.

### Zed

Zed's settings can only adjust language servers it already knows, so a new
one needs a small dev extension (see Zed's "Developing Extensions" docs):

- `extension.toml` declares the language server and the grammar:

  ```toml
  id = "nour"
  name = "Nour"
  version = "0.1.0"
  schema_version = 1

  [language_servers.nour]
  name = "nour lsp"
  languages = ["Nour"]

  [grammars.c]
  repository = "https://github.com/tree-sitter/tree-sitter-c"
  rev = "<commit>"
  ```

- `languages/nour/config.toml` maps the extension. Zed requires a grammar,
  and C's fits:

  ```toml
  name = "Nour"
  grammar = "c"
  path_suffixes = ["nour"]
  line_comments = ["// "]
  ```

- `Cargo.toml` sets `crate-type = ["cdylib"]` and depends on
  `zed_extension_api` (0.7.0 works).

- `src/lib.rs` implements `language_server_command` to return `nour` (found
  with `worktree.which("nour")`) and the argument `lsp`.

Install it with `zed: install dev extension`.

To run a `nour` that is not on `PATH`, set it in Zed's settings. Zed then
skips the extension's command, so `arguments` is required:

```json
{ "lsp": { "nour": { "binary": { "path": "/path/to/nour", "arguments": ["lsp"] } } } }
```

### VS Code (untested)

Nour has no VS Code extension. A generic LSP client can run the server; the
[Generic LSP Client](https://github.com/llllvvuu/vscode-glspc)
(`llllvvuu.glspc`) takes one server. In `settings.json`:

```json
{
	"files.associations": { "*.nour": "nour" },
	"glspc.serverCommand": "nour",
	"glspc.serverCommandArguments": ["lsp"],
	"glspc.languageId": "nour"
}
```

## Troubleshooting

The server writes logs to stderr, never stdout, and editors keep that in
their LSP log. In Neovim, `:checkhealth vim.lsp` shows whether the client
started; in Helix, `hx --health nour` shows whether it finds the server and
`:log-open` shows the log.

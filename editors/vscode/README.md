# Flax for VS Code

Syntax highlighting for `.flx` files and a problem matcher that turns
`flaxc --lint` output into editor squiggles.

## Install (no build step; it is a grammar-only extension)

```bash
# from the flaxc directory (the one holding editors/ and build/)
ln -sfn "$(pwd)/editors/vscode" ~/.vscode/extensions/flax-lang
```

Check the link resolves (`ls ~/.vscode/extensions/flax-lang/package.json`);
VS Code silently skips a dangling one.

Then reload VS Code (`Developer: Reload Window`). Files ending in `.flx`
are recognized as Flax.

## Diagnostics as you edit

Add a task to `.vscode/tasks.json` in the folder you open in VS Code (this
example assumes that folder is `flaxc/`; if you open its parent instead, use
`${workspaceFolder}/flaxc/build/flaxc`):

```json
{
  "version": "2.0.0",
  "tasks": [
    {
      "label": "flaxc lint",
      "type": "shell",
      "command": "${workspaceFolder}/build/flaxc",
      "args": ["--lint", "${file}"],
      "problemMatcher": "$flaxc",
      "presentation": { "reveal": "never" },
      "group": { "kind": "build", "isDefault": true }
    }
  ]
}
```

`Ctrl/Cmd+Shift+B` runs it; errors and warnings appear in the Problems
panel and inline, with their `E0xx`/`W0xx` codes. To lint on every save,
install any "run task on save" extension and point it at `flaxc lint`.

The matcher reads the flaxc diagnostic format
`<file>:<line>:<col>: error|warning: <message> [<code>]`.

## Scopes

| Construct | Scope |
|---|---|
| `process`, `top`, `inst`, `var`, `const`, `chan` | `storage.type.flax` |
| `in`, `out` | `storage.modifier.flax` |
| `if elif else while do loop select case par skip` | `keyword.control.flax` |
| `uN`, `bool` | `storage.type.primitive.flax` |
| channel in `C ! e`, `C ? x`, `case C ?` | `entity.name.tag.channel.flax` |
| `!` / `?` channel operators | `keyword.operator.channel.*.flax` |
| process / top names | `entity.name.function.flax` |
| numbers, `true`, `false` | `constant.*.flax` |

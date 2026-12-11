# Flax for Vim / Neovim

Syntax highlighting, filetype detection and a `:make` compiler plugin that
runs `flaxc --lint` and fills the quickfix list.

## Install

Vim: add the directory to the runtime path in `~/.vimrc`:

```vim
set runtimepath+=~/research/projects/async-hls/flaxc/editors/vim
```

Neovim (`~/.config/nvim/init.lua`):

```lua
vim.opt.runtimepath:append(vim.fn.expand("~/research/projects/async-hls/flaxc/editors/vim"))
```

Or copy `syntax/`, `ftdetect/`, `ftplugin/` and `compiler/` into
`~/.vim/` (Vim) or `~/.config/nvim/` (Neovim).

## Diagnostics

With a `.flx` buffer open:

```vim
:make          " runs flaxc --lint on the file
:copen         " show errors and warnings; :cnext / :cprev to jump
```

`flaxc` must be on `$PATH`, or set the path explicitly:

```vim
let g:flaxc_path = '~/research/projects/async-hls/flaxc/build/flaxc'
```

To lint on every save:

```vim
autocmd BufWritePost *.flx silent make! | silent redraw! | cwindow
```

Neovim users with ALE or nvim-lint can reuse the same command and the
error format `%f:%l:%c: %trror: %m,%f:%l:%c: %tarning: %m`.

" Vim compiler file for flaxc: `:make` lints the current .flx file.
" Diagnostic format: <file>:<line>:<col>: error|warning: <message> [<code>]
if exists("current_compiler")
  finish
endif
let current_compiler = "flaxc"

if exists(":CompilerSet") != 2
  command -nargs=* CompilerSet setlocal <args>
endif

" Override with: let g:flaxc_path = '/path/to/flaxc'
let s:flaxc = exists("g:flaxc_path") ? g:flaxc_path : "flaxc"
execute "CompilerSet makeprg=" . escape(s:flaxc, ' \') . "\\ --lint\\ %:S"
CompilerSet errorformat=%f:%l:%c:\ %trror:\ %m,%f:%l:%c:\ %tarning:\ %m,%-G%.%#

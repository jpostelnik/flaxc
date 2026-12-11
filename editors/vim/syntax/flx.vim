" Vim syntax file for Flax (.flx), the flaxc asynchronous HLS language.
" Maintainer: async-hls project (flaxc/editors/vim)
if exists("b:current_syntax")
  finish
endif

syn case match

" Keywords
syn keyword flxDecl      const process top inst var chan
syn keyword flxModifier  in out
syn keyword flxControl   if elif else while do loop select case par skip
syn keyword flxBoolean   true false

" Types: bool and u1..u64
syn keyword flxType      bool
syn match   flxType      "\<u[1-9][0-9]*\>"

" Numbers: decimal, hex, binary, with _ separators
syn match   flxNumber    "\<[0-9][0-9_]*\>"
syn match   flxNumber    "\<0[xX][0-9a-fA-F][0-9a-fA-F_]*\>"
syn match   flxNumber    "\<0[bB][01][01_]*\>"

" Declared names
syn match   flxProcName  "\(\<\(process\|top\)\s\+\)\@<=[A-Za-z][A-Za-z0-9_]*"
syn match   flxInstProc  "\(\<inst\s\+[A-Za-z][A-Za-z0-9_]*\s*=\s*\)\@<=[A-Za-z][A-Za-z0-9_]*"

" Channel actions: C ! e, C ? x, case C ?
syn match   flxChanOp    "[!?]"
syn match   flxChannel   "\<[A-Za-z][A-Za-z0-9_]*\(\s*[!?]\)\@="

" Operators
syn match   flxOperator  "==\|!=\|<=\|>=\|&&\|||\|<<\|>>"
syn match   flxOperator  "[-+*/%&|^~<>=:]"

" Comments last: when two patterns match at the same column, Vim picks the
" one defined last, so this keeps "//" and "/*" from matching as operators.
syn keyword flxTodo contained TODO FIXME XXX NOTE
syn match   flxLineComment  "//.*$" contains=flxTodo
syn region  flxBlockComment start="/\*" end="\*/" contains=flxTodo

hi def link flxLineComment  Comment
hi def link flxBlockComment Comment
hi def link flxTodo         Todo
hi def link flxDecl         Keyword
hi def link flxModifier     StorageClass
hi def link flxControl      Conditional
hi def link flxBoolean      Boolean
hi def link flxType         Type
hi def link flxNumber       Number
hi def link flxProcName     Function
hi def link flxInstProc     Type
hi def link flxChannel      Identifier
hi def link flxChanOp       Special
hi def link flxOperator     Operator

let b:current_syntax = "flx"

" Filetype plugin for Flax (.flx)
if exists("b:did_ftplugin")
  finish
endif
let b:did_ftplugin = 1

setlocal commentstring=//\ %s
setlocal comments=s1:/*,mb:*,ex:*/,://
setlocal shiftwidth=2 softtabstop=2 expandtab
setlocal iskeyword=@,48-57,_

" :make runs flaxc --lint on the current file and fills the quickfix list.
compiler flaxc

let b:undo_ftplugin = "setlocal commentstring< comments< shiftwidth< softtabstop< expandtab< iskeyword< makeprg< errorformat<"

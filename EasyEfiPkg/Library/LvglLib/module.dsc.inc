# LvglLib module fragment (S22)
# English comments here are house style for this directory, not a hard rule:
# committed .dsc/.inf files in this repo carry Chinese comments and build fine
# (docs/pins/S22-lvgl.md, "meta file encoding"). The one real constraint is
# no UTF-8 BOM.
[LibraryClasses]
  LvglLib|EasyEfiPkg/Library/LvglLib/LvglLib.inf

  # MdeLibs.dsc.inc only attaches CompilerIntrinsicsLib in its NULL form, so a
  # module that *names* it in [LibraryClasses] (LvglLib does: upstream LVGL
  # lets the compiler synthesise memcpy/memset for struct copies and zeroing
  # loops) needs the instance mapped by name. Same MdePkg instance, so this
  # does not duplicate symbols with the NULL entry.
  CompilerIntrinsicsLib|MdePkg/Library/CompilerIntrinsicsLib/CompilerIntrinsicsLib.inf

[Components]
  EasyEfiPkg/Library/LvglLib/LvglLib.inf

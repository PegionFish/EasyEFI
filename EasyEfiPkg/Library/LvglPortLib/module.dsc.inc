# LvglPortLib module fragment (S22)
# Encoding: UTF-8 without BOM. The only hard constraint is the missing BOM; the old
# "ASCII only, BaseTools parses meta files with the host locale" note was verified false
# for this repo (see docs/pins/S22-lvgl.md, "元文件编码": EasyEfiPkg.dsc, LogLib's fragment,
# Launcher.inf and TuiScreenLib.inf are committed, build-passing meta files with Chinese
# comments; this directory's own LvglPortLib.inf has 16 such lines). This fragment stays
# English simply because it was written that way -- nothing in the toolchain requires it.
[LibraryClasses]
  LvglPortLib|EasyEfiPkg/Library/LvglPortLib/LvglPortLib.inf
